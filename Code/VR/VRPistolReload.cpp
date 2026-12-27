#include "StdAfx.h"
#include "VRManager.h"

#include "Game.h"
#include "GameCVars.h"
#include "Single.h"
#include "Weapon.h"

namespace
{
	constexpr float holdPhase = 0.369f;
	constexpr float insertStart = 0.39483f;
	constexpr float insertEnd = 0.5f;
	constexpr float approachSeconds = 0.075f;
	// In change_mag_cock the support hand follows the slide on frames 46..49.
	// The slide stop sits slightly ahead of the actual end of travel.
	constexpr float pullStart = 46.f / 79.f;
	constexpr float pullEnd = 49.f / 79.f;
	constexpr float travel = 0.04633f;
	constexpr float stop = 0.04273f;
	constexpr float slideRestX = -0.03032f;
	constexpr float springSeconds = 4.f / 30.f;
	constexpr float dropSeconds = 0.45f;
	// Both chamber states use the "full" FMOD events. The "empt" names
	// from the older animation entries are not registered in weapons.fev.
	constexpr const char* ejectSound = "Sounds/weapons:socom:socom_reld_full_02_clipout";
	constexpr const char* insertSound = "Sounds/weapons:socom:socom_reld_full_03_clipin";
	constexpr const char* grabSound = "Sounds/weapons:socom:socom_reld_full_05_grab";
	constexpr const char* slideSound = "Sounds/weapons:socom:socom_reld_full_06_slide";

	// All SOCOM parts use the same local axes on both first-person rigs.
	QuatT MirrorPart(QuatT part)
	{
		part.t.z = -part.t.z;
		part.q.v.x = -part.q.v.x;
		part.q.v.y = -part.q.v.y;
		return part;
	}

	QuatT SupportWrist(ISkeletonPose& sample, int side)
	{
		const int body = sample.GetJointIDByName("SOCOM_Body");
		const QuatT local = sample.GetAbsJointByID(body).GetInverted()
			* sample.GetAbsJointByID(sample.GetJointIDByName("hand_L"));
		if (side == 0)
			return local;

		// Reflect around the gun, removing the animation's sway before mirroring.
		const Quat basis = sample.GetDefaultAbsJointByID(body).q;
		const Quat source = sample.GetDefaultAbsJointByID(sample.GetJointIDByName("hand_L")).q;
		const Quat target = sample.GetDefaultAbsJointByID(sample.GetJointIDByName("hand_R")).q;
		const Quat delta = basis * local.q * source.GetInverted();
		QuatT mirrored = MirrorPart(local);
		mirrored.q = basis.GetInverted() * Quat(delta.w, delta.v.x, -delta.v.y, -delta.v.z) * target;
		return mirrored;
	}

	ISkeletonPose* PistolSkeleton(CWeapon& weapon)
	{
		ICharacterInstance* fp = weapon.GetEntity()->GetCharacter(CItem::eIGS_FirstPerson);
		return fp ? fp->GetISkeletonPose() : nullptr;
	}

	CSingle& PistolMode(CWeapon& weapon)
	{
		// Both supported modes (Single and Burst) derive from CSingle.
		return *static_cast<CSingle*>(weapon.GetFireMode(weapon.GetCurrentFireMode()));
	}

	float SlideDistance(float initial, float pull, bool locked)
	{
		return clamp_tpl(initial + pull, locked ? stop : 0.f, travel);
	}
}

bool VRManager::PreparePistolRig()
{
	auto& rig = m_pistolRig;
	if (rig.ready)
		return true;
	const float now = gEnv->pTimer->GetAsyncCurTime();
	if (now < rig.retryAfter)
		return false;

	const uint32 frame = gEnv->pRenderer->GetFrameID();
	if (rig.loadDuration <= 0.f)
	{
		const char* model = "objects/weapons/us/socom/socom_right_fp.chr";
		if (!rig.magazinePose)
			rig.magazinePose = gEnv->pCharacterManager->CreateInstance(model);
		if (!rig.slidePose)
			rig.slidePose = gEnv->pCharacterManager->CreateInstance(model);
		ISkeletonPose* pose = rig.magazinePose ? rig.magazinePose->GetISkeletonPose() : nullptr;
		if (!pose || pose->GetJointIDByName("SOCOM_Body") < 0 || pose->GetJointIDByName("Magazine_Base") < 0
			|| pose->GetJointIDByName("hand_L") < 0 || pose->GetJointIDByName("hand_R") < 0)
		{
			rig.retryAfter = now + 1.f;
			return false;
		}
		rig.loadDuration = StartGripAnimation(*rig.magazinePose, "reload_chamber_empty_right_01");
		if (rig.loadDuration <= 0.f || !SampleGripAnimation(*rig.magazinePose, holdPhase))
		{
			rig.loadDuration = 0.f;
			rig.retryAfter = now + 1.f;
			return false;
		}
		rig.hasSlidePose = rig.slidePose && StartGripAnimation(*rig.slidePose, "change_mag_cock_right_01") > 0.f
			&& SampleGripAnimation(*rig.slidePose, pullStart);
		rig.sampleFrame = frame;
		return false;
	}
	if (frame == rig.sampleFrame)
		return false;
	ISkeletonPose& pose = *rig.magazinePose->GetISkeletonPose();
	const int mag = pose.GetJointIDByName("Magazine_Base");
	const int hand = pose.GetJointIDByName("hand_L");
	if (!SampleGripAnimation(*rig.magazinePose, holdPhase)
		|| pose.GetAbsJointByID(hand).t.GetDistance(pose.GetAbsJointByID(mag).t) > 0.18f
		|| pose.GetAbsJointByID(hand).t.GetDistance(pose.GetDefaultAbsJointByID(hand).t) < 0.001f)
	{
		rig.loadDuration = 0.f;
		rig.retryAfter = now + 0.25f;
		return false;
	}
	const QuatT part = pose.GetRelJointByID(mag);
	for (int side = 0; side < 2; ++side)
		rig.wristToMagazine[side] = SupportWrist(pose, side).GetInverted() * (side ? MirrorPart(part) : part);
	rig.ready = true;
	CryLogAlways("[VR SOCOM] reload %.3f s, slide pose %s", rig.loadDuration,
		rig.hasSlidePose ? "change_mag_cock_right_01" : "fallback");
	return true;
}

void VRManager::EjectPistolMagazine(CWeapon& weapon)
{
	const int side = GetPistolHand(weapon.GetEntityId());
	if (side < 0 || !weapon.HasVRMagazine() || !weapon.UsesVRManualReload())
		return;
	ISkeletonPose* live = PistolSkeleton(weapon);
	const int mag = live ? live->GetJointIDByName("Magazine_Base") : -1;
	int rounds = 0;
	if (mag < 0 || !PistolMode(weapon).RemoveVRMagazine(rounds))
		return;

	auto& drop = m_pistolDrops[side];
	drop.weapon = weapon.GetEntityId();
	drop.world = QuatT(weapon.GetEntity()->GetWorldTM()) * live->GetAbsJointByID(mag);
	drop.velocity = drop.world.q * Vec3(-0.15f, 1.2f, 0.f);
	drop.elapsed = 0.f;
	PlayReloadSound(weapon, ejectSound);
	ReloadPulse(side, 0.25f);
}

bool VRManager::ReleasePistolSlide(CWeapon& weapon)
{
	if (IsPistolSlideHeld(weapon.GetEntityId()))
		return true;
	if (!weapon.IsVRSlideLocked())
		return false;
	CSingle& mode = PistolMode(weapon);
	if (!weapon.IsBusy() && weapon.HasVRMagazine() && mode.GetAmmoCount() > 0)
	{
		mode.FeedVRRound();
		weapon.SetVRSlideLocked(false);
		PlayReloadSound(weapon, slideSound);
	}
	return true;
}

void VRManager::UpdatePistolReload(const bool (&down)[2], const bool (&pressed)[2], const bool (&valid)[2])
{
	auto& rig = m_pistolRig;
	auto& action = m_manualReload;
	rig.displayWeapon = 0;
	const float dt = min(0.05f, gEnv->pTimer->GetFrameTime());
	for (auto& drop : m_pistolDrops)
	{
		if (!drop.weapon)
			continue;
		drop.elapsed += dt;
		drop.velocity.z -= 9.81f * dt;
		drop.world.t += drop.velocity * dt;
		if (drop.elapsed >= dropSeconds || GetPistolHand(drop.weapon) < 0)
			drop = PistolDrop{};
	}

	CWeapon* left = GetHeldPistol(0);
	CWeapon* right = GetHeldPistol(1);
	CWeapon* pistol = left ? left : right;
	const int side = left ? 1 : 0;
	if (!pistol || (left && right) || !pistol->UsesVRManualReload() || pistol->IsModifying()
		|| !valid[0] || !valid[1] || IsHoldingGrenade(side) || GetPistolSupportHand() >= 0)
	{
		CancelManualReload();
		return;
	}
	const EntityId id = pistol->GetEntityId();
	CSingle& mode = PistolMode(*pistol);
	if (action.side >= 0 && (action.weapon != id || action.side != side || action.fireMode != &mode))
		CancelManualReload();
	if (!PreparePistolRig())
		return;
	ISkeletonPose* live = PistolSkeleton(*pistol);
	const int body = live ? live->GetJointIDByName("SOCOM_Body") : -1;
	if (body < 0 || live->GetJointIDByName("Magazine_Base") < 0 || live->GetJointIDByName("Slider_Base") < 0)
	{
		CancelManualReload();
		return;
	}

	const QuatT world(pistol->GetEntity()->GetWorldTM());
	const QuatT gun = world * live->GetAbsJointByID(body);
	const Vec3 controller = GetWorldControllerTransform(side).GetTranslation();
	const Vec3 hand = gun.GetInverted() * controller;
	const Matrix34 pouch = GetGrenadePickupTransform();
	const Vec3 center = pouch.TransformPoint(Vec3(-0.10f, 0.f, 0.10f));
	const bool reserve = pistol->GetInventoryAmmoCount(mode.GetAmmoType()) > 0 || g_pGameCVars->i_unlimitedammo;
	const bool canLoad = reserve && !pistol->HasVRMagazine();
	if (action.side < 0)
	{
		// Once the discarded magazine has fallen clear, reuse the same
		// skinned part to show the next magazine at the shared pouch.
		if (canLoad && m_pistolDrops[1 - side].weapon != id)
		{
			rig.displayWeapon = id;
			rig.magazineWorld = QuatT(pouch) * QuatT(live->GetDefaultAbsJointByID(body).q,
				Vec3(-0.10f, 0.f, 0.045f));
		}
		if (!pressed[side] || pistol->IsBusy())
			return;
		const float initial = pistol->IsVRSlideLocked() ? stop : 0.f;
		if (canLoad && controller.GetDistance(center) <= 0.10f)
		{
			if (!SampleGripAnimation(*rig.magazinePose, holdPhase))
				return;
			action.gesture = ReloadGesture::HeldMagazine;
			PlayReloadSound(*pistol, grabSound);
		}
		else if (hand.GetDistance(Vec3(slideRestX - initial, -0.14789f, 0.f)) <= 0.13f)
		{
			action.gesture = ReloadGesture::Bolt;
			action.start = hand;
			action.boltStart = action.boltProgress = initial;
		}
		else
			return;
		action.side = side;
		action.weapon = id;
		action.fireMode = &mode;
		ReloadPulse(side, 0.25f);
	}

	if (action.gesture == ReloadGesture::Seated)
	{
		if (!down[side])
			CancelManualReload();
		return;
	}
	if (IsVRBoltHeld())
	{
		if (action.gesture == ReloadGesture::Bolt && down[side])
		{
			const float distance = SlideDistance(action.boltStart, action.start.x - hand.x, pistol->IsVRSlideLocked());
			action.boltProgress = distance;
			if (!action.reachedRear && distance >= travel - 0.0001f)
			{
				mode.EjectVRRound();
				pistol->SetVRSlideLocked(false);
				action.reachedRear = true;
				ReloadPulse(side, 0.4f);
			}
			if (!action.reachedRear)
				return;
			if (pistol->HasVRMagazine() && mode.GetAmmoCount() == 0)
				action.boltProgress = max(stop, distance);
			if (action.boltProgress > travel * 0.08f)
				return;
		}
		else
		{
			if (action.gesture == ReloadGesture::Bolt && action.reachedRear)
				PlayReloadSound(*pistol, slideSound);
			action.gesture = ReloadGesture::BoltRelease;
			action.boltProgress = max(0.f, action.boltProgress - travel * dt / springSeconds);
		}

		// An empty seated magazine catches the slide. Without a magazine
		// the action closes on an empty chamber.
		if (pistol->IsVRSlideLocked() || (action.reachedRear && pistol->HasVRMagazine() && mode.GetAmmoCount() == 0))
		{
			pistol->SetVRSlideLocked(true);
			CancelManualReload();
			return;
		}
		if (action.boltProgress <= travel * 0.08f)
		{
			if (action.reachedRear)
			{
				mode.FeedVRRound();
				if (action.gesture == ReloadGesture::Bolt)
					PlayReloadSound(*pistol, slideSound);
			}
			if (action.gesture == ReloadGesture::Bolt)
				action.reachedRear = false;
			else
				CancelManualReload();
		}
		return;
	}

	if (!canLoad || (!down[side] && action.gesture == ReloadGesture::HeldMagazine))
	{
		CancelManualReload();
		return;
	}
	rig.displayWeapon = id;
	if (action.gesture == ReloadGesture::HeldMagazine)
	{
		action.heldWristWorld = world * pistol->CalcHandFromControllerInWeapon(side);
		rig.magazineWorld = action.heldWristWorld * rig.wristToMagazine[side];
		const int top = live->GetJointIDByName("Magazine_Top");
		const Vec3 tip = top >= 0 ? live->GetDefaultRelJointByID(top).t : Vec3(0.011f, -0.115f, 0.f);
		const Vec3 mouth = gun * Vec3(0.006f, 0.010f, 0.f);
		if ((rig.magazineWorld * tip).GetDistance(mouth) <= 0.085f)
		{
			action.gesture = ReloadGesture::InsertPistolMagazine;
			action.seatOffset = gun.GetInverted() * action.heldWristWorld;
			action.wrist = world.GetInverted() * action.heldWristWorld;
		}
		return;
	}

	// The click peaks about 130 ms into the event, as the magazine seats.
	const float previous = action.seatProgress;
	action.seatProgress += dt;
	if (previous < approachSeconds && action.seatProgress >= approachSeconds)
		PlayReloadSound(*pistol, insertSound);
	const float phase = insertStart + max(0.f, action.seatProgress - approachSeconds) / rig.loadDuration;
	if (phase >= insertEnd)
	{
		if (mode.SeatVRMagazine(-1))
		{
			action.gesture = ReloadGesture::Seated;
			rig.displayWeapon = 0;
		}
		else
			CancelManualReload();
	}
	else if (!SampleGripAnimation(*rig.magazinePose, phase))
		CancelManualReload();
}

void VRManager::PostProcessPistol(CWeapon& weapon, ISkeletonPose& live)
{
	const EntityId id = weapon.GetEntityId();
	const int body = live.GetJointIDByName("SOCOM_Body");
	const int mag = live.GetJointIDByName("Magazine_Base");
	const int slide = live.GetJointIDByName("Slider_Base");
	if (body < 0 || mag < 0 || slide < 0)
		return;
	const QuatT gun = live.GetAbsJointByID(body);
	auto& action = m_manualReload;
	auto& rig = m_pistolRig;
	if (!weapon.HasVRMagazine())
	{
		// The magazine is skinned to the FP model, not an attachment.
		const QuatT toGun = (QuatT(weapon.GetEntity()->GetWorldTM()) * gun).GetInverted();
		QuatT part = toGun * rig.magazineWorld;
		if (rig.displayWeapon != id)
		{
			// Keep the unused skinned part behind the camera.
			const Matrix34 view = gEnv->pSystem->GetViewCamera().GetMatrix();
			part = QuatT(IDENTITY);
			part.t = toGun * (view.GetTranslation() - view.GetColumn1());
			for (const auto& drop : m_pistolDrops)
				if (drop.weapon == id)
					part = toGun * drop.world;
		}
		else if (action.weapon == id && action.gesture == ReloadGesture::InsertPistolMagazine)
		{
			ISkeletonPose& pose = *rig.magazinePose->GetISkeletonPose();
			const int side = action.side;
			const float t = clamp_tpl(action.seatProgress / approachSeconds, 0.f, 1.f);
			const float blend = t * t * (3.f - 2.f * t);
			const QuatT target = pose.GetRelJointByID(pose.GetJointIDByName("Magazine_Base"));
			part = QuatT::CreateNLerp(action.seatOffset * rig.wristToMagazine[side],
				side ? MirrorPart(target) : target, blend);
			action.wrist = gun * QuatT::CreateNLerp(action.seatOffset, SupportWrist(pose, side), blend);
		}
		live.SetPostProcessQuat(mag, part);
	}

	const bool held = IsPistolSlideHeld(id);
	if (!held && !weapon.IsVRSlideLocked())
		return;
	const float distance = held ? action.boltProgress : stop;
	QuatT slider = live.GetRelJointByID(slide);
	slider.t.x = slideRestX - distance;
	live.SetPostProcessQuat(slide, slider);
	if (!held || action.gesture == ReloadGesture::BoltRelease)
		return;

	if (rig.hasSlidePose)
	{
		// Match the nonlinear translation keys so the fingers stay on the slide.
		const float keys[] = { 0.f, 0.01201f, 0.03432f, travel };
		const int i = distance < keys[1] ? 0 : (distance < keys[2] ? 1 : 2);
		const float key = float(i) + (distance - keys[i]) / (keys[i + 1] - keys[i]);
		const float phase = pullStart + (pullEnd - pullStart) * key / 3.f;
		if (SampleGripAnimation(*rig.slidePose, phase))
		{
			ISkeletonPose& pose = *rig.slidePose->GetISkeletonPose();
			QuatT wrist = SupportWrist(pose, action.side);
			wrist.t.x += slider.t.x - pose.GetRelJointByID(pose.GetJointIDByName("Slider_Base")).t.x;
			action.wrist = gun * wrist;
			return;
		}
	}
	action.wrist = weapon.CalcHandFromControllerInWeapon(action.side);
	action.wrist.t = gun * (slider.t + Vec3(-0.064f, -0.049f, action.side ? -0.008f : 0.008f));
}
