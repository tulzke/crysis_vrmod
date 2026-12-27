#include "StdAfx.h"
#include "VRManager.h"

#include "Game.h"
#include "Shotgun.h"
#include "Weapon.h"

namespace
{
	constexpr float shellHold = 0.30f;
	constexpr float shellStart = 0.38f;
	constexpr float shellEnd = 0.50f;
	constexpr float approachSeconds = 0.075f;
	constexpr float pumpBackStart = 0.35f;
	constexpr float pumpBackEnd = 0.46f;
	constexpr float pumpForwardStart = 0.55f;
	constexpr float pumpForwardEnd = 0.73f;
	constexpr float pumpSlack = 0.010f;
	constexpr float defaultTravel = 0.100f;

	float SmoothStep(float t)
	{
		t = clamp_tpl(t, 0.f, 1.f);
		return t * t * (3.f - 2.f * t);
	}

	float PumpPhase(const SVRShotgunPump& pump)
	{
		return pump.reachedRear
			? pumpForwardStart + (pumpForwardEnd - pumpForwardStart) * (1.f - pump.position)
			: pumpBackStart + (pumpBackEnd - pumpBackStart) * pump.position;
	}

	// The weapon axis in two-handed mode is the line between the controllers.
	// Work in that frame so that aiming and moving the whole gun cannot rack it.
	float PumpPosition(float position, float travel, float span, float& anchor, bool canOpen, bool& unlocked)
	{
		float pull = anchor - span;
		if (!unlocked)
		{
			if (!canOpen)
			{
				// Don't accumulate a pull while the action is locked.
				anchor = span;
				return position;
			}
			if (pull <= pumpSlack)
				return position;
			unlocked = true;
			pull -= pumpSlack;
		}
		anchor = span;
		const float next = position + pull / travel;
		if (next <= 0.001f)
		{
			unlocked = false;
			return 0.f;
		}
		return next >= 0.999f ? 1.f : next;
	}

	// The skinned shell's origin is its base. Receiver X is forward, Y up.
	// Bring the nose through the loading gate, then slide along the magazine.
	QuatT GuideShell(const QuatT& receiver, const Vec3& port, const QuatT& inHand, float progress)
	{
		const float align = SmoothStep((progress - 0.08f) / 0.48f);
		const float slide = SmoothStep((progress - 0.40f) / 0.60f);
		const Vec3 base = port + Vec3(-0.027f + 0.112f * slide, -0.009f + 0.030f * slide, 0.f);
		const QuatT target = receiver * QuatT(Quat::CreateRotationZ(0.20f * (1.f - slide)), base);
		return QuatT::CreateNLerp(inHand, target, align);
	}
}

bool VRManager::PrepareShotgunRig()
{
	auto& rig = m_shotgunRig;
	if (rig.ready)
		return true;
	const float now = gEnv->pTimer->GetAsyncCurTime();
	if (now < rig.retryAfter)
		return false;
	const uint32 frame = gEnv->pRenderer->GetFrameID();
	const char* model = "objects/weapons/us/shotgun/shotgun_fp.chr";
	if (!rig.shellPose)
		rig.shellPose = gEnv->pCharacterManager->CreateInstance(model);
	if (!rig.pumpPose)
		rig.pumpPose = gEnv->pCharacterManager->CreateInstance(model);
	ISkeletonPose* load = rig.shellPose ? rig.shellPose->GetISkeletonPose() : nullptr;
	ISkeletonPose* pump = rig.pumpPose ? rig.pumpPose->GetISkeletonPose() : nullptr;
	const int shell = load ? load->GetJointIDByName("shell") : -1;
	const int thumb = load ? load->GetJointIDByName("thumb_L03") : -1;
	const int hand = load ? load->GetJointIDByName("hand_L") : -1;
	const int lever = pump ? pump->GetJointIDByName("action_lever") : -1;
	if (shell < 0 || thumb < 0 || hand < 0 || lever < 0 || load->GetJointIDByName("hand_R") < 0
		|| load->GetJointIDByName("weapon") < 0 || load->GetJointIDByName("mag_port") < 0)
	{
		rig.retryAfter = now + 1.f;
		return false;
	}

	// Streamed CAFs can still be in the bind pose on the first frame.
	if (rig.loadDuration <= 0.f)
	{
		rig.loadDuration = StartGripAnimation(*rig.shellPose, "reload_loop_01");
		if (rig.loadDuration <= 0.f || StartGripAnimation(*rig.pumpPose, "fire_bullets_right_01") <= 0.f
			|| !SampleGripAnimation(*rig.pumpPose, pumpBackStart))
		{
			rig.loadDuration = 0.f;
			rig.retryAfter = now + 1.f;
			CryLogAlways("[VR shotgun] waiting for reload_loop_01 and fire_bullets_right_01");
			return false;
		}
		rig.leverRest = pump->GetRelJointByID(lever);
		rig.sampleFrame = frame;
		SampleGripAnimation(*rig.shellPose, shellHold);
		return false;
	}
	if (frame == rig.sampleFrame)
		return false;
	if (!SampleGripAnimation(*rig.shellPose, shellHold) || !SampleGripAnimation(*rig.pumpPose, pumpBackEnd))
	{
		rig.loadDuration = 0.f;
		rig.retryAfter = now + 0.25f;
		return false;
	}
	const QuatT round = load->GetAbsJointByID(shell);
	const float handDistance = round.t.GetDistance(load->GetAbsJointByID(hand).t);
	const bool bindPose = load->GetAbsJointByID(hand).t.GetDistance(load->GetDefaultAbsJointByID(hand).t) < 0.001f
		&& round.t.GetDistance(load->GetDefaultAbsJointByID(shell).t) < 0.001f;
	if (bindPose || handDistance > 0.25f)
	{
		rig.loadDuration = 0.f;
		rig.retryAfter = now + 1.f;
		CryLogAlways("[VR shotgun] waiting for held shell pose (wrist distance %.3f)", handDistance);
		return false;
	}
	for (int side = 0; side < 2; ++side)
		rig.wristToShell[side] = WristRelativeTo(*load, round, 0, side).GetInverted();
	rig.thumbToShell = load->GetAbsJointByID(thumb).GetInverted() * round;
	const float measured = rig.leverRest.t.GetDistance(pump->GetRelJointByID(lever).t);
	rig.travel = measured > 0.035f && measured < 0.20f ? measured : defaultTravel;
	rig.ready = true;
	CryLogAlways("[VR shotgun] pump %.3f m (sample %.3f), shell grip %.3f m, loop %.3f s",
		rig.travel, measured, handDistance, rig.loadDuration);
	return true;
}

void VRManager::UpdateShotgunReload(CWeapon& weapon, const bool (&down)[2], const bool (&pressed)[2],
	const bool (&valid)[2])
{
	auto& interaction = m_manualReload;
	auto& rig = m_shotgunRig;
	auto& grip = m_shotgunGrip;
	const EntityId id = weapon.GetEntityId();
	auto* mode = static_cast<CShotgun*>(weapon.GetFireMode(weapon.GetCurrentFireMode()));
	const int main = GetHandSide(WEAPON_HAND);
	const int off = 1 - main;
	const int support = IsWeaponHeldOnlyByOffHand(id) ? off : main;
	const int side = 1 - support;
	if ((interaction.side >= 0 && (interaction.weapon != id || interaction.side != side || interaction.fireMode != mode))
		|| (grip.weapon && grip.weapon != id))
		CancelManualReload();
	if (!IsHandHoldingWeapon(support) || !valid[support] || !valid[side])
	{
		CancelManualReload();
		return;
	}

	// Input and chamber state must still work while the animation bank streams.
	const bool ready = PrepareShotgunRig();
	auto& pump = weapon.GetVRPump();
	const bool twoHands = IsMainHandGrippingWeapon() && m_offHandWeapon == id;
	if (twoHands)
	{
		if (interaction.side >= 0)
			CancelManualReload();
		const float span = GetWorldControllerTransform(main).GetTranslation().GetDistance(
			GetWorldControllerTransform(off).GetTranslation());
		const bool loaded = weapon.HasVRChamberedRound(*mode);
		if (grip.weapon != id || (pump.position == 0.f && grip.loaded != loaded))
		{
			grip = ShotgunGrip{};
			grip.weapon = id;
			grip.span = span;
			grip.unlocked = pump.position > 0.f;
			grip.loaded = loaded;
			grip.soundExtreme = pump.position;
			grip.pulling = pump.reachedRear;
		}
		const float previous = pump.position;
		const bool locked = !grip.unlocked;
		const bool canOpen = !loaded || down[off];
		pump.position = PumpPosition(previous, rig.travel, span, grip.span, canOpen, grip.unlocked);
		if (locked && grip.unlocked && loaded)
			ReloadPulse(off, 0.35f);

		grip.soundExtreme = grip.pulling ? max(grip.soundExtreme, pump.position) : min(grip.soundExtreme, pump.position);
		if (fabsf(pump.position - grip.soundExtreme) >= 0.15f)
		{
			grip.pulling = !grip.pulling;
			grip.soundExtreme = pump.position;
			PlayReloadSound(weapon, grip.pulling ? "Sounds/weapons:shotgun:shotgun_sel_cock_03_cock1"
				: "Sounds/weapons:shotgun:shotgun_sel_cock_04_cock2");
		}
		if (pump.position == 1.f && !pump.reachedRear)
		{
			mode->ReachVRPumpRear();
			ReloadPulse(off, 0.45f);
		}
		else if (pump.position == 0.f && previous > 0.f)
		{
			if (pump.reachedRear)
				ReloadPulse(off, 0.4f);
			mode->CloseVRPump();
		}
	}
	else
		grip = ShotgunGrip{};

	if (!ready)
		return;
	const Matrix34 pouch = GetGrenadePickupTransform();
	const Vec3 center = pouch.TransformPoint(Vec3(-0.10f, 0.f, 0.10f));
	const bool reserve = weapon.GetInventoryAmmoCount(mode->GetAmmoType()) > 0;
	rig.displayWeapon = reserve ? id : 0;
	rig.shellWorld = QuatT(pouch) * QuatT(Quat::CreateRotationZ(gf_PI * 0.5f), Vec3(-0.10f, -0.025f, 0.10f));
	if (twoHands || IsHandHoldingWeapon(side) || IsHoldingGrenade(side))
	{
		if (interaction.side >= 0)
			CancelManualReload();
		return;
	}
	if (interaction.side < 0)
	{
		if (!pressed[side] || !reserve || GetWorldControllerTransform(side).GetTranslation().GetDistance(center) > 0.10f)
			return;
		interaction.weapon = id;
		interaction.side = side;
		interaction.fireMode = mode;
		interaction.gesture = ReloadGesture::HeldShell;
		ReloadPulse(side, 0.25f);
	}
	if (interaction.gesture == ReloadGesture::Seated)
	{
		if (!down[side])
			CancelManualReload();
		return;
	}
	if (!reserve || (!down[side] && interaction.gesture == ReloadGesture::HeldShell))
	{
		CancelManualReload();
		return;
	}

	ICharacterInstance* fp = weapon.GetEntity()->GetCharacter(CItem::eIGS_FirstPerson);
	ISkeletonPose* live = fp ? fp->GetISkeletonPose() : nullptr;
	const int port = live ? live->GetJointIDByName("mag_port") : -1;
	if (port < 0)
	{
		CancelManualReload();
		return;
	}
	const QuatT world(weapon.GetEntity()->GetWorldTM());
	if (interaction.gesture == ReloadGesture::HeldShell)
	{
		SampleGripAnimation(*rig.shellPose, shellHold);
		interaction.heldWristWorld = world * weapon.CalcHandFromControllerInWeapon(side);
		rig.shellWorld = interaction.heldWristWorld * rig.wristToShell[side];
		const Vec3 nose = rig.shellWorld * Vec3(0.051f, 0.f, 0.f);
		const Vec3 gate = world * live->GetAbsJointByID(port).t;
		if (mode->CanInsertVRShell() && nose.GetDistance(gate) <= 0.085f)
		{
			interaction.gesture = ReloadGesture::InsertShell;
			interaction.seatProgress = 0.f;
			interaction.seatOffset = world.GetInverted() * interaction.heldWristWorld;
			interaction.wrist = interaction.seatOffset;
		}
		return;
	}

	// Once the shell reaches the port the loading gesture finishes on its own.
	// Reserve and weapon counts change together only at the end of the animation.
	if (!mode->CanInsertVRShell())
	{
		CancelManualReload();
		return;
	}
	const float previous = interaction.seatProgress;
	interaction.seatProgress += gEnv->pTimer->GetFrameTime();
	const float insertSeconds = (shellEnd - shellStart) * rig.loadDuration;
	const float soundTime = approachSeconds + (0.38382f - shellStart) * rig.loadDuration;
	if (previous < soundTime && interaction.seatProgress >= soundTime)
		PlayReloadSound(weapon, "Sounds/weapons:shotgun:shell_insert");
	if (interaction.seatProgress >= approachSeconds + insertSeconds)
	{
		if (mode->InsertVRShell())
			interaction.gesture = ReloadGesture::Seated;
		else
			CancelManualReload();
		rig.displayWeapon = 0;
		return;
	}
	const float phase = shellStart + max(0.f, interaction.seatProgress - approachSeconds) / rig.loadDuration;
	if (!SampleGripAnimation(*rig.shellPose, phase))
		CancelManualReload();
}

void VRManager::PostProcessShotgun(CWeapon& weapon, ISkeletonPose& live)
{
	auto& rig = m_shotgunRig;
	rig.pumpHandWeapon = 0;
	const int root = live.GetJointIDByName("weapon");
	const int lever = live.GetJointIDByName("action_lever");
	const int shell = live.GetJointIDByName("shell");
	const int gate = live.GetJointIDByName("mag_port");
	if (root < 0 || lever < 0 || shell < 0 || gate < 0)
		return;
	const EntityId id = weapon.GetEntityId();
	const QuatT receiver = live.GetAbsJointByID(root);
	const auto& pump = weapon.GetVRPump();
	if (pump.position > 0.f)
	{
		const QuatT rest = rig.ready ? rig.leverRest : live.GetDefaultRelJointByID(lever);
		QuatT slide = rest;
		slide.t.x -= pump.position * rig.travel;
		if (rig.ready && SampleGripAnimation(*rig.pumpPose, PumpPhase(pump)))
		{
			ISkeletonPose* sample = rig.pumpPose->GetISkeletonPose();
			const QuatT pose = sample->GetRelJointByID(sample->GetJointIDByName("action_lever"));
			// A streamed animation can briefly report the rest pose at the rear.
			if (pose.t.GetDistance(slide.t) < 0.035f)
				slide = pose;
		}
		live.SetPostProcessQuat(lever, slide);
		if (m_offHandWeapon == id)
		{
			const int side = GetHandSide(OFF_HAND);
			QuatT wrist = WristRelativeTo(live, receiver, 0, side);
			wrist.t += slide.t - rest.t;
			rig.pumpWrist = receiver * wrist;
			rig.pumpHandWeapon = id;
		}
	}

	if (!rig.ready || rig.displayWeapon != id)
		return;
	const QuatT worldToGun = QuatT(weapon.GetEntity()->GetWorldTM()).GetInverted();
	QuatT round = worldToGun * rig.shellWorld;
	auto& interaction = m_manualReload;
	if (interaction.weapon == id && interaction.gesture == ReloadGesture::InsertShell)
	{
		ISkeletonPose* sample = rig.shellPose->GetISkeletonPose();
		const QuatT source = sample->GetAbsJointByID(sample->GetJointIDByName("weapon"));
		const float blend = SmoothStep(interaction.seatProgress / approachSeconds);
		const float progress = clamp_tpl((interaction.seatProgress - approachSeconds)
			/ ((shellEnd - shellStart) * rig.loadDuration), 0.f, 1.f);
		const QuatT target = receiver * WristRelativeTo(*sample, source, 0, interaction.side);
		interaction.wrist = QuatT::CreateNLerp(interaction.seatOffset, target, blend);
		const QuatT port = sample->GetRelJointByID(sample->GetJointIDByName("mag_port"));
		const QuatT closed = live.GetDefaultRelJointByID(gate);
		live.SetPostProcessQuat(gate, QuatT::CreateNLerp(closed, port, blend));

		// Follow the thumb instead of the animated shell bone, which the
		// original clip hides under the palm before it reaches the tube.
		const QuatT thumb = sample->GetAbsJointByID(sample->GetJointIDByName("thumb_L03"));
		const QuatT held = interaction.wrist * rig.wristToShell[interaction.side];
		QuatT guided = receiver * source.GetInverted() * thumb * rig.thumbToShell;
		if (interaction.side == 1)
		{
			QuatT local = receiver.GetInverted() * guided;
			local.t.z = -local.t.z;
			local.q.v.x = -local.q.v.x;
			local.q.v.y = -local.q.v.y;
			guided = receiver * local;
		}
		round = GuideShell(receiver, closed.t, QuatT::CreateNLerp(held, guided, blend), progress);
	}
	// Use the original first-person skinned shell for the pouch, grip and
	// insertion. The separate shell effect mesh represents a spent hull.
	live.SetPostProcessQuat(shell, receiver.GetInverted() * round);
}
