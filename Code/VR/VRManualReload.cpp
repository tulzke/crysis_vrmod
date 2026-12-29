#include "StdAfx.h"
#include "VRManager.h"

#include "Game.h"
#include "GameCVars.h"
#include "HandPoses.h"
#include "IDebrisMgr.h"
#include "ISound.h"
#include "OpenXRRuntime.h"
#include "Player.h"
#include "Single.h"
#include "VRRenderer.h"
#include "Weapon.h"

namespace
{
	enum RifleProfile { ScarProfile, FY71Profile, SmgProfile, Dsg1Profile };

	// Times are normalized to reload_chamberempty_01.
	constexpr float smgInsertStart = 0.34707f;
	constexpr float smgInsertEnd = 0.36182f;
	constexpr float smgApproachSeconds = 0.035f;
	constexpr float smgGripStart = 0.54f;
	constexpr float smgGripEnd = 0.58982f;

	struct ReloadProfile
	{
		const char* weapon;
		const char* character;
		const char* magazine;
		const char* incendiaryMagazine;
		const char* droppedMagazine;
		const char* droppedIncendiaryMagazine;
		const char* boltJoints[4];
		float magazinePhase;
		float boltPhase;
		int boltSourceHand;
		float ejectStart;
		float ejectPressed;
		float ejectEnd;
		const char* grabClip;
		const char* clipOut;
		const char* clipIn;
		const char* unfoldHandle;
		const char* boltBack;
		const char* boltForward;
		const char* magazineJoint = "magazine";
		const char* ejectJoint = "mag_eject";
		float returnStart = 0.f;
		float returnEnd = 0.f;

		float ReturnSeconds(float clipDuration) const { return (returnEnd - returnStart) * clipDuration; }
		bool SkinnedMagazine() const { return magazine == nullptr; }
	};

	const ReloadProfile profiles[] = {
		// Reverse the SCAR press on release. Later frames push the catch into the magazine.
		{ "SCAR", "objects/weapons/us/scar/scar_l-c_fp.chr",
			"objects/weapons/attachments/magazine_rifle/magazine_rifle_fp.cgf", nullptr,
			"objects/weapons/attachments/magazine_rifle/magazine_rifle_tp.cgf", nullptr,
			{ "lever_handle_term", "lever_handle", "lever_main", "lever_term" }, 0.48f, 0.66146f, 0, 0.18f, 0.19777f, 0.18f,
			"Sounds/weapons:scar:scar_reload_02_grabclip",
			"Sounds/weapons:scar:scar_reload_03_clipout",
			"Sounds/weapons:scar:scar_reload_04_clipin",
			"Sounds/weapons:scar:scar_reload_05_mvtcock",
			"Sounds/weapons:scar:scar_reload_06_cockback",
			"Sounds/weapons:scar:scar_reload_07_cockfwd" },
		{ "FY71", "objects/weapons/asian/fy71/fy_71_fp.chr",
			"objects/weapons/asian/fy71/fy71_clip_fp.cgf", "objects/weapons/asian/fy71/fy71_inc_clip_fp.cgf",
			"objects/weapons/asian/fy71/fy71_clip_tp.cgf", "objects/weapons/asian/fy71/fy71_inc_clip_tp.cgf",
			{ "lever_01", "lever", nullptr, nullptr }, 0.42f, 0.75f, 1, 0.16f, 0.22f, 0.25f,
			nullptr,
			"Sounds/weapons:fy71:fy71_reload_02_clipout",
			"Sounds/weapons:fy71:fy71_reload_03_clipin",
			nullptr,
			"Sounds/weapons:fy71:fy71_reload_04_chockback",
			"Sounds/weapons:fy71:fy71_reload_05_cockfwd" },
		{ "SMG", "objects/weapons/us/smg/smg_fp.chr",
			nullptr, nullptr, nullptr, nullptr,
			{ "lever" }, 0.34f, smgGripStart, 0, 0.f, 0.f, 0.f,
			nullptr,
			"Sounds/weapons:smg:smg_reload_02_grabpull_clip",
			"Sounds/weapons:smg:smg_reload_03_clip_in",
			nullptr,
			"Sounds/weapons:smg:smg_reload_05_cock1",
			"Sounds/weapons:smg:smg_reload_06_cock2",
			"mag", nullptr, 0.65682f, 0.68265f },
		{ "DSG1", "objects/weapons/us/sniper_dsg1/sniper_dsg1_fp.chr",
			nullptr, nullptr, nullptr, nullptr,
			{ "lever_handle" }, 0.2643f, 0.75f, 1, 25.f / 106.f, 0.24585f, 27.f / 106.f,
			"Sounds/weapons:sniperrifle:sniper_reload_02_grabclip",
			"Sounds/weapons:sniperrifle:sniper_reload_04_clip_out",
			"Sounds/weapons:sniperrifle:sniper_reload_05_clip_in",
			nullptr,
			"Sounds/weapons:sniperrifle:sniper_sel_cock_02_cock1",
			"Sounds/weapons:sniperrifle:sniper_sel_cock_03_cock2",
			"magazine", "mag_eject_base", 0.80808f, 0.83391f }
	};

	const char* BoltStrokeSound(const ReloadProfile& profile, float distance, float& extreme, bool& pulling)
	{
		// The bank has separate back and forward one-shots. Require actual
		// travel before changing direction so tracking noise cannot retrigger them.
		constexpr float stroke = 0.012f;
		extreme = pulling ? max(extreme, distance) : min(extreme, distance);
		if (fabsf(distance - extreme) < stroke)
			return nullptr;
		extreme = distance;
		pulling = !pulling;
		return pulling ? profile.boltBack : profile.boltForward;
	}

	int GetProfileIndex(const CWeapon& weapon)
	{
		const char* name = weapon.GetEntity()->GetClass()->GetName();
		for (int i = 0; i < int(std::size(profiles)); ++i)
			if (strcmp(name, profiles[i].weapon) == 0)
				return i;
		return -1;
	}

	int FindReloadJoint(ISkeletonPose& pose, const char* name)
	{
		return name ? pose.GetJointIDByName(name) : -1;
	}

	constexpr float feedCutoffDepth = 0.001f;
	constexpr float magazineDropDepth = 0.005f;
	constexpr float magazineSeatDepth = 0.010f;
	constexpr float magazineSeatSeconds = 0.100f;
	// Allow for rounding when projecting a controller delta into the magazine axes.
	constexpr float depthEpsilon = 1e-6f;
	constexpr float seatPressSeconds = 0.060f;
	constexpr float seatReturnSeconds = 0.090f;

	bool AdvanceEjectPhase(const ReloadProfile& profile, float& elapsed, float dt, float clipDuration,
		bool held, bool click, float& phase)
	{
		const float press = click ? seatPressSeconds : (profile.ejectPressed - profile.ejectStart) * clipDuration;
		const float release = click ? seatReturnSeconds : fabsf(profile.ejectEnd - profile.ejectPressed) * clipDuration;
		if (elapsed >= press + release)
			return false;

		// Keep one clock across both halves of a click, even when a frame straddles the peak.
		const float previous = elapsed;
		elapsed += dt;
		// Avoid repeating a boundary frame due to accumulated float error.
		if (fabsf(elapsed - press) < 1e-6f)
			elapsed = press;
		if (fabsf(elapsed - (press + release)) < 1e-6f)
			elapsed = press + release;
		if (held)
			elapsed = min(elapsed, press);
		else if (!click && previous < press)
			elapsed = press;
		if (elapsed < press)
			phase = profile.ejectStart + (profile.ejectPressed - profile.ejectStart) * (elapsed / press);
		else if (held || previous < press)
			phase = profile.ejectPressed;
		else if (elapsed >= press + release)
			phase = profile.ejectEnd;
		else
		{
			const float t = (elapsed - press) / release;
			phase = profile.ejectPressed + (profile.ejectEnd - profile.ejectPressed) * t;
		}
		return true;
	}

	constexpr float magazineTravel = 0.030f;
	constexpr float insertionRadius = 0.11f;
	constexpr float releaseRadius = 0.15f;
	constexpr float pouchGrabRadius = 0.10f;
	constexpr float scarBoltFoldStart = 0.66146f;
	constexpr float scarBoltFoldEnd = 0.69f;

	// Contact points in the first-person meshes: the raised end of SCAR's
	// 96 mm lever_handle and the protruding tab on FY71's lever.
	const Vec3 scarTab(0.066f, 0.002f, 0.f);
	const Vec3 fyTab(0.004f, 0.f, 0.019f);
	const Vec3 dsgTab(0.f, 0.f, 0.043f);

	const Vec3& LeverTab(int profile)
	{
		if (profile == Dsg1Profile)
			return dsgTab;
		return profile == FY71Profile ? fyTab : scarTab;
	}

	// Front upper edges measured in the two FY71 first-person magazine meshes.
	// Local X points forward, Y up and Z across the receiver.
	const Vec3 fyHook(0.039f, 0.f, 0.f);
	const Vec3 fyIncendiaryHook(0.035f, 0.027f, 0.f);

	Vec3 MagazinePull(const Vec3& delta, const QuatT& socket)
	{
		const Vec3 forward = socket.q.GetColumn0();
		const Vec3 down = -socket.q.GetColumn1();
		return forward * max(0.f, delta.Dot(forward)) + down * max(0.f, delta.Dot(down));
	}

	float MagazineDepth(const Vec3& delta, const QuatT& socket, bool curved)
	{
		return curved ? MagazinePull(delta, socket).GetLength() : -delta.z;
	}

	// Remember the last deliberate direction through a pause or small tracking jitter.
	void TrackMagazineDirection(float depth, float& extreme, bool& inserting)
	{
		constexpr float reversal = 0.00075f;
		if (depth < extreme - reversal)
			inserting = true;
		else if (depth > extreme + reversal)
			inserting = false;
		extreme = inserting ? min(extreme, depth) : max(extreme, depth);
	}

	bool ShouldSeatMagazine(float depth, bool inserting, bool held)
	{
		if (held)
			return inserting && depth < feedCutoffDepth - depthEpsilon;
		return depth < magazineDropDepth - depthEpsilon || (inserting && depth <= magazineSeatDepth + depthEpsilon);
	}

	QuatT GuidedMagazine(const QuatT& socket, const Vec3* hook, float depth)
	{
		QuatT part = socket;
		if (!hook)
		{
			part.t.z -= depth;
			return part;
		}

		// Rock the rear edge out around the front catch, then clear the catch.
		// Insertion traverses the same curve in reverse.
		const float t = clamp_tpl(depth / magazineTravel, 0.f, 1.f);
		const Quat rock = Quat::CreateRotationZ(DEG2RAD(10.f) * t * (2.f - t));
		part.q = socket.q * rock;
		const Vec3 pivot = *hook;
		part.t = socket * pivot - part.q * pivot - socket.q.GetColumn1() * (0.022f * t * t);
		return part;
	}

	QuatT SeatingMagazine(const QuatT& socket, const Vec3* hook, float depth, const QuatT& offset, float progress)
	{
		const float t = progress * progress * (3.f - 2.f * progress);
		return GuidedMagazine(socket, hook, depth * (1.f - t))
			* QuatT::CreateNLerp(offset, QuatT(IDENTITY), t);
	}

	QuatT MirrorScarPose(QuatT pose)
	{
		// In the receiver and lever bone frames, local Z runs across the rifle.
		// Reflect both bases so the result remains a proper rotation.
		pose.t.z = -pose.t.z;
		pose.q.v.x = -pose.q.v.x;
		pose.q.v.y = -pose.q.v.y;
		return pose;
	}

	// Like the SOCOM support hand, reflect in the moving part's own frame.
	// Its local Z is across the gun, even when the reload rolls the entire model.
	QuatT SupportWristOnPart(ISkeletonPose& sample, int part, int side)
	{
		const int left = FindReloadJoint(sample, "hand_L");
		QuatT local = sample.GetAbsJointByID(part).GetInverted() * sample.GetAbsJointByID(left);
		if (side == 0)
			return local;

		const int right = FindReloadJoint(sample, "hand_R");
		const Quat basis = sample.GetDefaultAbsJointByID(part).q;
		const Quat delta = basis * local.q * sample.GetDefaultAbsJointByID(left).q.GetInverted();
		local.t.z = -local.t.z;
		local.q = basis.GetInverted() * Quat(delta.w, delta.v.x, -delta.v.y, -delta.v.z)
			* sample.GetDefaultAbsJointByID(right).q;
		return local;
	}

	bool AtSmgMagazineWell(const QuatT& magazine, const QuatT& socket)
	{
		// In the seated mag frame, the top lip is 5.4 mm above the pivot
		// and the bottom of the grip is 146.9 mm below it (SMG_fp.chr).
		const QuatT local = socket.GetInverted() * magazine;
		const Vec3 lip = local * Vec3(0.f, 0.0054f, 0.f);
		const float gap = -0.1469f - lip.y;
		// Allow one frame of overshoot, but reject sideways or inverted approaches.
		return gap <= 0.008f + depthEpsilon && gap >= -0.045f
			&& sqr(lip.x) + sqr(lip.z) <= sqr(0.045f) && fabsf(local.q.w) > 0.85f;
	}

	float DistanceToSegment(const Vec3& point, const Vec3& start, const Vec3& end)
	{
		const Vec3 line = end - start;
		const float lengthSquared = line.GetLengthSquared();
		const float along = lengthSquared > 0.000001f
			? clamp_tpl((point - start).Dot(line) / lengthSquared, 0.f, 1.f) : 0.f;
		return point.GetDistance(start + line * along);
	}

	void ShowReloadMagazine(IEntity& entity, const Matrix34& world)
	{
		entity.SetWorldTM(world);
		if (entity.IsHidden())
			entity.Hide(false);
	}

	// Measure the controller against the same magazine transform used for extraction.
	float MagazineDistance(IStatObj& mesh, const QuatT& socket, const Vec3& hand)
	{
		const Vec3 local = socket.GetInverted() * hand;
		const AABB bounds = mesh.GetAABB();
		const Vec3 nearest(clamp_tpl(local.x, bounds.min.x, bounds.max.x),
			clamp_tpl(local.y, bounds.min.y, bounds.max.y),
			clamp_tpl(local.z, bounds.min.z, bounds.max.z));
		return local.GetDistance(nearest);
	}
}

void VRManager::PlayReloadSound(CWeapon& weapon, const char* event, unsigned int startMs)
{
	if (!event || !g_pGameCVars->i_soundeffects || !weapon.IsSoundEnabled())
		return;
	if (IEntitySoundProxy* proxy = weapon.GetSoundProxy(true))
	{
		const tSoundID id = proxy->PlaySound(event, Vec3(ZERO), FORWARD_DIRECTION, FLAG_SOUND_2D, eSoundSemantic_Weapon);
		if (startMs && id != INVALID_SOUNDID)
		{
			if (ISound* sound = proxy->GetSound(id))
				sound->SetCurrentSamplePos(startMs, true);
		}
	}
}

void VRManager::ReloadPulse(int side, float amplitude)
{
	gXR->GetInput()->SendHapticEvent(side == 0 ? LEFT_HAND : RIGHT_HAND, 0.035f, amplitude);
}

QuatT VRManager::WristRelativeTo(ISkeletonPose& pose, const QuatT& part, int sourceSide, int targetSide)
{
	const int source = FindReloadJoint(pose, sourceSide == 0 ? "hand_L" : "hand_R");
	const int target = FindReloadJoint(pose, targetSide == 0 ? "hand_L" : "hand_R");
	QuatT wrist = pose.GetAbsJointByID(source);
	if (targetSide != sourceSide)
	{
		const Quat delta = wrist.q * pose.GetDefaultAbsJointByID(source).q.GetInverted();
		wrist.q = Quat(delta.w, delta.v.x, -delta.v.y, -delta.v.z) * pose.GetDefaultAbsJointByID(target).q;
		wrist.t.x = 2.f * part.t.x - wrist.t.x;
	}
	return part.GetInverted() * wrist;
}

VRManager::ReloadRig* VRManager::GetReloadRig(CWeapon& weapon)
{
	const int index = GetProfileIndex(weapon);
	if (index < 0)
		return nullptr;
	static_assert(std::size(m_reloadRigs) == std::size(profiles));
	ReloadRig& rig = m_reloadRigs[index];
	const ReloadProfile& profile = profiles[index];
	if (rig.ready || (profile.SkinnedMagazine() && rig.reloadClipDuration > 0.f))
	{
		if (!rig.gripSamplesReady && m_manualReload.side < 0)
			RefreshReloadGripPose(rig, index);
		return rig.ready ? &rig : nullptr;
	}
	const float now = gEnv->pTimer->GetAsyncCurTime();
	if (now < rig.retryAfter)
		return nullptr;
	rig.retryAfter = now + 1.f;

	if (!rig.magazinePose)
		rig.magazinePose = gEnv->pCharacterManager->CreateInstance(profile.character);
	if (!rig.boltPose)
		rig.boltPose = gEnv->pCharacterManager->CreateInstance(profile.character);
	if (!rig.magazinePose || !rig.boltPose)
		return nullptr;

	ISkeletonPose* mag = rig.magazinePose->GetISkeletonPose();
	ISkeletonPose* bolt = rig.boltPose->GetISkeletonPose();
	if (!mag || !bolt)
		return nullptr;
	const int socketId = FindReloadJoint(*mag, profile.magazineJoint);
	const int magHand = FindReloadJoint(*mag, "hand_L_term");
	const int boltHand = FindReloadJoint(*bolt, profile.boltSourceHand == 0 ? "hand_L_term" : "hand_R_term");
	if (socketId < 0 || magHand < 0 || boltHand < 0 || FindReloadJoint(*mag, "hand_L") < 0
		|| FindReloadJoint(*mag, "hand_R") < 0 || FindReloadJoint(*bolt, "hand_L") < 0 || FindReloadJoint(*bolt, "hand_R") < 0)
		return nullptr;

	// The catch moves while the fingers stay on the magazine grip pose.
	if (profile.ejectJoint && !rig.ejectPose)
		rig.ejectPose = gEnv->pCharacterManager->CreateInstance(profile.character);
	if (rig.ejectPose && StartGripAnimation(*rig.ejectPose, "reload_chamberempty_01") > 0.f)
		SampleGripAnimation(*rig.ejectPose, profile.ejectStart);

	// SMG and DSG1 have a translating lever directly under "weapon". Both
	// start in battery in the empty clip. DSG1 has no chamber-full clip.
	if (profile.SkinnedMagazine())
	{
		const int tip = FindReloadJoint(*mag, index == SmgProfile ? "mag_01" : "magazine_term");
		if (tip < 0 || !StartGripAnimation(*rig.magazinePose, "reload_chamberempty_01"))
			return nullptr;
		rig.reloadClipDuration = StartGripAnimation(*rig.boltPose, "reload_chamberempty_01");
		if (rig.reloadClipDuration <= 0.f)
			return nullptr;
		rig.boltJointIndex = rig.boltMovingIndex = 0;
		rig.magazineGrip = mag->GetDefaultRelJointByID(tip).t * 0.5f;
		RefreshReloadGripPose(rig, index);
		return nullptr; // The hand poses are sampled on the next frame.
	}

	if (!StartGripAnimation(*rig.magazinePose, "reload_chamberfull_01")
		|| !StartGripAnimation(*rig.boltPose, "reload_chamberempty_01")
		|| !SampleGripAnimation(*rig.magazinePose, 0.f) || !SampleGripAnimation(*rig.boltPose, 0.f))
		return nullptr;

	if (IStatObj* mesh = gEnv->p3DEngine->LoadStatObj(profile.magazine))
		if (!mesh->IsDefaultObject())
			rig.magazineGrip = mesh->GetAABB().GetCenter();
	int joints[4];
	QuatT closedAbs[4];
	QuatT emptyAbs[4];
	for (int i = 0; i < 4; ++i)
	{
		joints[i] = FindReloadJoint(*bolt, profile.boltJoints[i]);
		if (joints[i] < 0)
			continue;
		const int closedJoint = FindReloadJoint(*mag, profile.boltJoints[i]);
		if (closedJoint < 0)
			return nullptr;
		closedAbs[i] = mag->GetAbsJointByID(closedJoint);
		emptyAbs[i] = bolt->GetAbsJointByID(joints[i]);
		rig.boltJoints[i].closed = mag->GetRelJointByID(closedJoint);
		rig.boltJoints[i].empty = bolt->GetRelJointByID(joints[i]);
	}

	rig.reloadClipDuration = StartGripAnimation(*rig.magazinePose, "reload_chamberempty_01");
	if (rig.reloadClipDuration <= 0.f
		|| !SampleGripAnimation(*rig.magazinePose, 0.f))
		return nullptr;
	const Vec3 magazineHandStart = mag->GetAbsJointByID(FindReloadJoint(*mag, "hand_L")).t;
	const Vec3 boltHandStart = bolt->GetAbsJointByID(
		FindReloadJoint(*bolt, profile.boltSourceHand == 0 ? "hand_L" : "hand_R")).t;

	if (!SampleGripAnimation(*rig.magazinePose, profile.magazinePhase))
		return nullptr;
	const float magazineHandMovement = magazineHandStart.GetDistance(
		mag->GetAbsJointByID(FindReloadJoint(*mag, "hand_L")).t);
	for (int side = 0; side < 2; ++side)
		rig.magazineToWrist[side] = WristRelativeTo(*mag, mag->GetAbsJointByID(socketId), 0, side);

	// Prefer a handle or its helper over the bolt body when both describe the same travel.
	float boltTime = 0.f;
	float bestBoltScore = 0.f;
	float nearestBoltGrip = FLT_MAX;
	float nearestBoltTime = 0.f;
	int nearestHandle = -1;
	int handle = -1;
	for (int frame = 1; frame < 60; ++frame)
	{
		const float time = frame / 60.f;
		SampleGripAnimation(*rig.boltPose, time);
		for (int i = 0; i < 4; ++i)
		{
			if (joints[i] < 0)
				continue;
			// lever_term participates in the SCAR animation hierarchy, but
			// interaction remains on the handle candidates used previously.
			if (index == ScarProfile && i == 3)
				continue;
			// Use the same FY71 joint for the grip pose and interaction zone.
			if (index == FY71Profile && i != 1)
				continue;
			const Vec3 part = bolt->GetAbsJointByID(joints[i]).t;
			const float back = closedAbs[i].t.y - part.y;
			const float wristDistance = bolt->GetAbsJointByID(boltHand).t.GetDistance(part);
			const float gripScore = wristDistance + 0.006f * i;
			if (gripScore < nearestBoltGrip)
			{
				nearestBoltGrip = gripScore;
				nearestBoltTime = time;
				nearestHandle = i;
			}
			const float score = back - 0.25f * wristDistance - 0.005f * i;
			if (back > 0.015f && score > bestBoltScore)
			{
				bestBoltScore = score;
				boltTime = time;
				handle = i;
			}
		}
	}
	if (handle < 0)
	{
		// Some stock reloads only release the bolt. Keep the closest authored hand pose.
		handle = nearestHandle;
		boltTime = nearestBoltTime;
	}
	if (handle < 0)
		return nullptr;
	rig.boltJointIndex = handle;
	rig.boltMovingIndex = handle == 0 && joints[1] >= 0 ? 1 : handle;
	if (!SampleGripAnimation(*rig.boltPose, boltTime))
		return nullptr;
	const QuatT rear = bolt->GetAbsJointByID(joints[handle]);
	rig.handle = closedAbs[handle];
	const Vec3 travel = rear.t - rig.handle.t;
	rig.boltAxis = travel.GetNormalizedSafe(Vec3(0, -1, 0));
	rig.boltTravel = travel.GetLength();
	for (int i = 0; i < 4; ++i)
		if (joints[i] >= 0)
			rig.boltJoints[i].rear = bolt->GetRelJointByID(joints[i]);
	if (rig.boltTravel < 0.025f || rig.boltAxis.y > -0.5f)
	{
		// If the clip only releases the bolt, animate the movable candidate along the receiver.
		rig.boltAxis = Vec3(0, -1, 0);
		rig.boltTravel = 0.065f;
		const int moving = rig.boltMovingIndex;
		for (int i = 0; i < 4; ++i)
			if (joints[i] >= 0)
				rig.boltJoints[i].rear = rig.boltJoints[i].closed;
		const int parent = bolt->GetParentIDByID(joints[moving]);
		if (parent >= 0)
			rig.boltJoints[moving].rear.t += bolt->GetAbsJointByID(parent).q.GetInverted()
				* (rig.boltAxis * rig.boltTravel);
	}
	rig.emptyBolt = clamp_tpl((emptyAbs[handle].t - rig.handle.t).Dot(rig.boltAxis) / rig.boltTravel, 0.f, 1.f);
	for (int side = 0; side < 2; ++side)
	{
		if (!SampleGripAnimation(*rig.boltPose, profile.boltPhase))
			return nullptr;
		rig.boltToWrist[side] = WristRelativeTo(*bolt, bolt->GetAbsJointByID(joints[handle]),
			profile.boltSourceHand, side);
	}
	const float boltHandMovement = boltHandStart.GetDistance(bolt->GetAbsJointByID(
		FindReloadJoint(*bolt, profile.boltSourceHand == 0 ? "hand_L" : "hand_R")).t);
	if (index == FY71Profile)
		CryLogAlways("[VR reload FY71] initial hand motion: magazine %.3f m, bolt %.3f m",
			magazineHandMovement, boltHandMovement);
	rig.ready = true;
	CryLogAlways("[VR reload] %s: %s, magazine %.2f, bolt %.2f, travel %.3f m, empty position %.2f",
		profile.weapon, profile.boltJoints[handle], profile.magazinePhase, profile.boltPhase, rig.boltTravel, rig.emptyBolt);
	return &rig;
}

void VRManager::RefreshReloadGripPose(ReloadRig& rig, int profileIndex)
{
	const uint32 frame = gEnv->pRenderer->GetFrameID();
	const float now = gEnv->pTimer->GetAsyncCurTime();
	if (now < rig.nextGripSampleTime || frame == rig.gripSamplingFrame)
		return;

	ISkeletonPose* mag = rig.magazinePose->GetISkeletonPose();
	ISkeletonPose* bolt = rig.boltPose->GetISkeletonPose();
	if (!mag || !bolt)
		return;
	const int magHand = FindReloadJoint(*mag, "hand_L");
	const ReloadProfile& profile = profiles[profileIndex];
	const int magPart = FindReloadJoint(*mag, profile.magazineJoint);
	const int boltHand = FindReloadJoint(*bolt, profile.boltSourceHand == 0 ? "hand_L" : "hand_R");
	const int boltPart = rig.boltJointIndex >= 0 ? FindReloadJoint(*bolt, profile.boltJoints[rig.boltJointIndex]) : -1;
	if (magHand < 0 || magPart < 0 || boltHand < 0 || boltPart < 0)
		return;

	if (rig.gripSamplingStage == 0)
	{
		// Read one pose per character per frame. The engine can reuse the
		// first sample of a frame even after a manual seek within that frame.
		const float rearPhase = profileIndex == SmgProfile ? 51.f / 78.f : 85.f / 106.f;
		if (!SampleGripAnimation(*rig.magazinePose, 0.f)
			|| !SampleGripAnimation(*rig.boltPose, profile.SkinnedMagazine() ? rearPhase : 0.f))
			return;
		if (profile.SkinnedMagazine())
		{
			// Measure relative to the receiver, excluding the turn of the gun.
			const int closed = FindReloadJoint(*mag, profile.boltJoints[0]);
			if (closed < 0)
				return;
			auto& lever = rig.boltJoints[0];
			lever.closed = lever.empty = mag->GetRelJointByID(closed);
			lever.rear = bolt->GetRelJointByID(boltPart);
			rig.boltTravel = lever.closed.t.x - lever.rear.t.x;
			if (rig.boltTravel < 0.025f)
				return; // Still streaming the clip.
			rig.magazineSocket = mag->GetRelJointByID(magPart);
		}
		rig.magazineHandStart = mag->GetAbsJointByID(magHand).t;
		rig.boltHandStart = bolt->GetAbsJointByID(boltHand).t;
		rig.gripSamplingFrame = frame;
		rig.gripSamplingStage = 1;
		return;
	}

	if (!SampleGripAnimation(*rig.magazinePose, profile.magazinePhase)
		|| !SampleGripAnimation(*rig.boltPose, profile.boltPhase))
		return;
	const float magazineMovement = rig.magazineHandStart.GetDistance(mag->GetAbsJointByID(magHand).t);
	const float boltMovement = rig.boltHandStart.GetDistance(bolt->GetAbsJointByID(boltHand).t);
	rig.gripSamplingStage = 0;
	rig.gripSamplingFrame = frame;
	if (magazineMovement < 0.002f || boltMovement < 0.002f)
	{
		if (!rig.reportedMissingReloadPose)
		{
			CryLogAlways("[VR reload %s] waiting for sampled hand movement: magazine %.3f m, bolt %.3f m",
				profile.weapon, magazineMovement, boltMovement);
			rig.reportedMissingReloadPose = true;
		}
		rig.nextGripSampleTime = now + 1.f;
		return;
	}

	for (int side = 0; side < 2; ++side)
	{
		rig.magazineToWrist[side] = profile.SkinnedMagazine() ? SupportWristOnPart(*mag, magPart, side)
			: WristRelativeTo(*mag, mag->GetAbsJointByID(magPart), 0, side);
		rig.boltToWrist[side] = profileIndex == SmgProfile ? SupportWristOnPart(*bolt, boltPart, side)
			: WristRelativeTo(*bolt, bolt->GetAbsJointByID(boltPart), profile.boltSourceHand, side);
	}
	rig.gripSamplesReady = true;
	rig.ready = true;
	const float seconds = profile.ReturnSeconds(rig.reloadClipDuration);
	if (seconds > 0.f)
	{
		CryLogAlways("[VR reload %s] stroke %.2f mm, return %.2f ms, %.3f m/s",
			profile.weapon, rig.boltTravel * 1000.f, seconds * 1000.f, rig.boltTravel / seconds);
	}
	CryLogAlways("[VR reload %s] grip poses sampled across frames: magazine %.3f m, bolt %.3f m",
		profile.weapon, magazineMovement, boltMovement);
}

IEntity* VRManager::PrepareReloadMagazineModel(EntityId& id, const char* mesh, const Vec3& position)
{
	IEntity* entity = gEnv->pEntitySystem->GetEntity(id);
	if (!entity)
	{
		SEntitySpawnParams params;
		params.pClass = gEnv->pEntitySystem->GetClassRegistry()->GetDefaultClass();
		params.sName = "VR magazine display";
		params.nFlags = ENTITY_FLAG_CLIENT_ONLY | ENTITY_FLAG_NO_SAVE | ENTITY_FLAG_NO_PROXIMITY;
		params.vPosition = position;
		entity = gEnv->pEntitySystem->SpawnEntity(params);
		if (!entity)
			return nullptr;
		entity->Hide(true);
		id = entity->GetId();
	}
	if (!entity->GetStatObj(0) || strcmpi(entity->GetStatObj(0)->GetFilePath(), mesh) != 0)
	{
		if (entity->LoadGeometry(0, mesh) != 0)
		{
			entity->Hide(true);
			return nullptr;
		}
		entity->SetSlotFlags(0, (entity->GetSlotFlags(0) | ENTITY_SLOT_RENDER) & ~ENTITY_SLOT_RENDER_NEAREST);
		if (auto* proxy = static_cast<IEntityRenderProxy*>(entity->GetProxy(ENTITY_PROXY_RENDER)))
			if (IRenderNode* node = proxy->GetRenderNode())
			{
				node->SetViewDistRatio(255);
				node->SetRndFlags(ERF_RENDER_ALWAYS, true);
				node->SetRndFlags(ERF_REGISTER_BY_POSITION, true);
			}
	}
	if (!entity->GetStatObj(0) || entity->GetStatObj(0)->IsDefaultObject())
	{
		entity->Hide(true);
		return nullptr;
	}
	SyncEquipmentCloak(*entity, GetLocalPlayer());
	return entity;
}

void VRManager::MagazineDrop::Update(float dt, bool active)
{
	elapsed += dt;
	velocity.z -= 9.81f * dt;
	world.t += velocity * dt;
	if (elapsed >= 0.45f || !active)
		*this = MagazineDrop{};
}

void VRManager::EjectSmgMagazine(CWeapon& weapon)
{
	if (GetProfileIndex(weapon) != SmgProfile || !weapon.HasVRMagazine() || !IsMainHandGrippingWeapon()
		|| m_grippedWeapon != weapon.GetEntityId() || IsReloadingByHand(weapon.GetEntityId()))
		return;

	const ReloadProfile& profile = profiles[SmgProfile];
	ICharacterInstance* fp = weapon.GetEntity()->GetCharacter(CItem::eIGS_FirstPerson);
	ISkeletonPose* live = fp ? fp->GetISkeletonPose() : nullptr;
	const int mag = live ? FindReloadJoint(*live, profile.magazineJoint) : -1;
	auto* mode = static_cast<CSingle*>(weapon.GetFireMode(weapon.GetCurrentFireMode()));
	int rounds = 0;
	if (mag < 0 || !GetReloadRig(weapon) || !mode->RemoveVRMagazine(rounds))
		return;

	const int hand = GetHandSide(WEAPON_HAND);
	m_rifleDrop.weapon = weapon.GetEntityId();
	m_rifleDrop.world = QuatT(weapon.GetEntity()->GetSlotWorldTM(CItem::eIGS_FirstPerson)) * live->GetAbsJointByID(mag);
	m_rifleDrop.velocity = GetControllerWorldVelocity(hand) - m_rifleDrop.world.q.GetColumn1() * 1.2f;
	m_rifleDrop.elapsed = 0.f;
	PlayReloadSound(weapon, profile.clipOut);
	ReloadPulse(hand, 0.25f);
}

void VRManager::CancelManualReload()
{
	m_shotgunGrip = ShotgunGrip{};
	m_shotgunRig.displayWeapon = 0;
	m_shotgunRig.pumpHandWeapon = 0;
	m_pistolRig.displayWeapon = 0;
	m_manualReload = ReloadInteraction{};
	HideRifleReloadModels();
}

void VRManager::HideRifleReloadModels()
{
	for (EntityId id : {m_reloadMagazineModel, m_reloadPouchModel})
	{
		IEntity* entity = gEnv->pEntitySystem->GetEntity(id);
		if (entity && !entity->IsHidden())
			entity->Hide(true);
	}
}

void VRManager::DropReloadMagazine(const Matrix34& weaponInPlayer, const char* mesh, bool isFY71, int hand)
{
	const Matrix34 world = GetBaseVRTransform(true) * weaponInPlayer * Matrix34(m_manualReload.magazineInWeapon);
	if (!mesh)
	{
		// The SMG and DSG1 have a single skinned magazine, like SOCOM.
		m_rifleDrop.weapon = m_manualReload.weapon;
		m_rifleDrop.world = QuatT(world);
		m_rifleDrop.velocity = GetControllerWorldVelocity(hand);
		m_rifleDrop.elapsed = 0.f;
		return;
	}
	IDebrisMgr* debris = g_pGame->GetIGameFramework()->GetDebrisMgr();
	IEntity* held = gEnv->pEntitySystem->GetEntity(m_reloadMagazineModel);
	if (!debris || !held || !held->GetStatObj(0))
		return;

	// Only the third-person meshes have collision geometry. Match the grip
	// centers and axes, keeping the cloaked first-person display for reuse.
	const Vec3 center = world.TransformPoint(held->GetStatObj(0)->GetAABB().GetCenter());
	const Matrix33 axes = isFY71
		? Matrix33(Vec3(0, 0, 1), Vec3(1, 0, 0), Vec3(0, 1, 0))
		: Matrix33::CreateRotationZ(-0.5f * gf_PI);
	SEntitySpawnParams spawn;
	spawn.pClass = gEnv->pEntitySystem->GetClassRegistry()->GetDefaultClass();
	spawn.sName = "VR dropped magazine";
	spawn.nFlags = ENTITY_FLAG_CLIENT_ONLY | ENTITY_FLAG_NO_SAVE | ENTITY_FLAG_NO_PROXIMITY;
	spawn.vPosition = center;
	spawn.qRotation = Quat(Matrix33(world) * axes);
	IEntity* entity = gEnv->pEntitySystem->SpawnEntity(spawn);
	if (!entity)
		return;
	if (entity->LoadGeometry(0, mesh) != 0 || !entity->GetStatObj(0) || entity->GetStatObj(0)->IsDefaultObject())
	{
		gEnv->pEntitySystem->RemoveEntity(entity->GetId());
		return;
	}
	entity->SetPos(center - spawn.qRotation * entity->GetStatObj(0)->GetAABB().GetCenter());

	SEntityPhysicalizeParams params;
	params.type = PE_RIGID;
	params.nSlot = 0;
	params.mass = 0.3f;
	params.nFlagsOR = pef_never_affect_triggers | pef_cannot_squash_players;
	entity->Physicalize(params);
	IPhysicalEntity* body = entity->GetPhysics();
	pe_status_nparts parts;
	if (!body || body->GetStatus(&parts) <= 0)
	{
		gEnv->pEntitySystem->RemoveEntity(entity->GetId());
		return;
	}
	pe_params_part collision;
	collision.flagsAND = ~(geom_colltype_player | geom_colltype_vehicle | geom_colltype_ray);
	collision.flagsColliderAND = collision.flagsColliderOR = geom_colltype_debris;
	body->SetParams(&collision);

	pe_action_set_velocity release;
	release.v = GetControllerWorldVelocity(hand, &release.w);
	// The tracking origin is at the grip, while physics expects the velocity at the center of mass.
	pe_status_dynamics dynamics;
	const Vec3 origin = body->GetStatus(&dynamics) ? dynamics.centerOfMass : center;
	release.v += release.w.Cross(origin - GetWorldControllerTransform(hand).GetTranslation());
	body->Action(&release);
	pe_action_awake wake;
	body->Action(&wake);
	debris->AddPiece(entity);
}

void VRManager::UpdateManualReload(CPlayer* player, const bool (&down)[2], const bool (&pressed)[2],
	const bool (&valid)[2])
{
	auto& interaction = m_manualReload;
	CWeapon* weapon = player ? player->GetWeapon(player->GetCurrentItemId()) : nullptr;
	const bool active = weapon && weapon->UsesVRManualReload() && weapon->IsSelected();
	if (m_rifleDrop.weapon)
		m_rifleDrop.Update(min(0.05f, gEnv->pTimer->GetFrameTime()), active && m_rifleDrop.weapon == weapon->GetEntityId());
	const bool shotgun = active && weapon->UsesVRPump();
	const bool pistol = active && UsesIndependentPistolGrip(*weapon);
	ReloadRig* rig = active && !shotgun && !pistol ? GetReloadRig(*weapon) : nullptr;
	for (auto& other : m_reloadRigs)
		if (!weapon || &other != rig || other.ejectWeapon != weapon->GetEntityId())
			other.ejectWeapon = 0;
	if ((!rig && !shotgun && !pistol) || !player->CanUseVRWeaponSlots() || !gXR->ArePosesValid() || !gVRRenderer->ShouldRenderVR()
		|| gEnv->pConsole->IsOpened() || weapon->IsModifying())
	{
		CancelManualReload();
		return;
	}

	// Shotguns and pistols use their own skinned parts, even when there
	// was no active reload gesture to cancel on the previous rifle.
	if (!rig)
		HideRifleReloadModels();
	if (pistol)
	{
		if (m_shotgunGrip.weapon || m_shotgunRig.displayWeapon || (interaction.weapon && GetPistolHand(interaction.weapon) < 0))
			CancelManualReload();
		UpdatePistolReload(down, pressed, valid);
		return;
	}
	m_pistolRig.displayWeapon = 0;
	if (shotgun)
	{
		UpdateShotgunReload(*weapon, down, pressed, valid);
		return;
	}
	m_shotgunGrip = ShotgunGrip{};
	m_shotgunRig.displayWeapon = 0;
	auto* mode = static_cast<CSingle*>(weapon->GetFireMode(weapon->GetCurrentFireMode()));
	const int profileIndex = GetProfileIndex(*weapon);
	const ReloadProfile& profile = profiles[profileIndex];
	const bool isFY71 = profileIndex == FY71Profile;
	const bool smg = profileIndex == SmgProfile;
	const bool rightLever = isFY71 || profileIndex == Dsg1Profile;
	const bool skinned = profile.SkinnedMagazine();
	if (skinned)
		HideRifleReloadModels();

	// Once released, the spring runs independently of the support hand.
	const float returnSeconds = profile.ReturnSeconds(rig->reloadClipDuration);
	if (returnSeconds > 0.f && interaction.gesture == ReloadGesture::BoltRelease && interaction.weapon == weapon->GetEntityId())
	{
		interaction.boltProgress = max(0.f, interaction.boltProgress - gEnv->pTimer->GetFrameTime() / returnSeconds);
		if (interaction.boltProgress <= 0.f)
		{
			if (interaction.reachedRear)
				mode->FeedVRRound();
			CancelManualReload();
		}
		return;
	}
	const auto startEjector = [&](bool click)
	{
		if (rig->ejectPose && SampleGripAnimation(*rig->ejectPose, profile.ejectStart))
		{
			rig->ejectWeapon = weapon->GetEntityId();
			rig->ejectTime = 0.f;
			rig->ejectClick = click;
		}
	};
	if (rig->ejectWeapon)
	{
		float phase;
		const float previous = rig->ejectTime;
		if (!AdvanceEjectPhase(profile, rig->ejectTime, gEnv->pTimer->GetFrameTime(),
			rig->reloadClipDuration, interaction.ejectHeld, rig->ejectClick, phase)
			|| (previous != rig->ejectTime && !SampleGripAnimation(*rig->ejectPose, phase)))
			rig->ejectWeapon = 0;
	}
	ICharacterInstance* character = weapon->GetEntity()->GetCharacter(CItem::eIGS_FirstPerson);
	ISkeletonPose* live = character ? character->GetISkeletonPose() : nullptr;
	const int magazineId = live ? FindReloadJoint(*live, profile.magazineJoint) : -1;
	const int handleId = live ? FindReloadJoint(*live, profile.boltJoints[rig->boltJointIndex]) : -1;
	if (magazineId < 0 || handleId < 0)
	{
		CancelManualReload();
		return;
	}

	// The reload clip moves the entire rifle. The seated magazine belongs to
	// the live rifle, even while its attachment is hidden during extraction.
	IAttachmentManager* attachments = skinned ? nullptr : character->GetIAttachmentManager();
	IAttachment* magazine = attachments ? attachments->GetInterfaceByName("magazine") : nullptr;
	const QuatT offset = magazine ? magazine->GetAttRelativeDefault() : QuatT(IDENTITY);
	const int receiverId = FindReloadJoint(*live, "weapon");
	if (receiverId < 0)
	{
		CancelManualReload();
		return;
	}
	const QuatT receiver = live->GetAbsJointByID(receiverId);
	const QuatT socket = skinned ? receiver * rig->magazineSocket : live->GetAbsJointByID(magazineId) * offset;
	const bool incendiary = profile.incendiaryMagazine && weapon->GetAccessory("FY71IncendiaryAmmo");
	const char* mesh = incendiary ? profile.incendiaryMagazine : profile.magazine;
	const char* droppedMesh = incendiary ? profile.droppedIncendiaryMagazine : profile.droppedMagazine;
	const Vec3* hook = isFY71 ? (incendiary ? &fyIncendiaryHook : &fyHook) : nullptr;
	const Matrix34 grenade = GetGrenadePickupTransform();
	const Vec3 pouchCenter = grenade.TransformPoint(Vec3(-0.10f, 0.f, 0.10f));
	const auto updatePouch = [&]()
	{
		if (skinned)
			return; // PostProcessManualReload places the single magazine bone.
		const bool holdingFresh = (interaction.gesture == ReloadGesture::HeldMagazine
			|| interaction.gesture == ReloadGesture::Seating) && interaction.removedRounds < 0;
		if (!holdingFresh && weapon->GetInventoryAmmoCount(mode->GetAmmoType()) > 0)
		{
			if (IEntity* entity = PrepareReloadMagazineModel(m_reloadPouchModel, mesh, pouchCenter))
			{
				Matrix34 pouch = grenade * Matrix34(QuatT(socket.q, Vec3(ZERO)));
				pouch.SetTranslation(pouchCenter - pouch.TransformVector(entity->GetStatObj(0)->GetAABB().GetCenter()));
				ShowReloadMagazine(*entity, pouch);
			}
		}
		else if (IEntity* entity = gEnv->pEntitySystem->GetEntity(m_reloadPouchModel))
			entity->Hide(true);
	};

	const int main = GetHandSide(WEAPON_HAND);
	const int support = IsWeaponHeldOnlyByOffHand(weapon->GetEntityId()) ? 1 - main : main;
	const int side = 1 - support;
	if (!IsHandHoldingWeapon(support)
		|| IsHandHoldingWeapon(side) || IsHoldingGrenade(side) || !valid[side] || !valid[support]
		|| weapon->IsBusy() || weapon->IsReloading())
	{
		if (interaction.side >= 0)
			CancelManualReload();
		updatePouch();
		return;
	}

	if (interaction.side >= 0 && (interaction.side != side || interaction.weapon != weapon->GetEntityId()
		|| interaction.fireMode != mode || interaction.ammo != mode->GetAmmoType()))
	{
		CancelManualReload();
		updatePouch();
		return;
	}
	if (interaction.side < 0 && !pressed[side])
	{
		updatePouch();
		return;
	}

	// The FP entity can still have last frame's transform. Measure both hands
	// in the same tracking sample so locomotion cannot move the hand in the socket.
	Matrix34 weaponInPlayer = GetWeaponGripInPlayer(*weapon, support)
		* (support == main ? weapon->GetInverseGripTransform() : m_offHandToWeapon);
	const Matrix34 base = GetBaseVRTransform(true);
	const Vec3 correction = WeaponCollisionOffset(*weapon, base * weaponInPlayer);
	weaponInPlayer.AddTranslation(base.GetInvertedFast().TransformVector(correction));
	const Matrix34 controllerInWeapon = weaponInPlayer.GetInvertedFast() * GetControllerWeaponTransform(side);
	const QuatT controllerWrist = weapon->CalcHandFromControllerInWeapon(side, controllerInWeapon);
	const Vec3 hand = controllerInWeapon.GetTranslation();
	const QuatT magazineToWrist = offset.GetInverted() * rig->magazineToWrist[side];
	const QuatT wristToMagazine = magazineToWrist.GetInverted();
	IAttachmentObject* binding = magazine ? magazine->GetIAttachmentObject() : nullptr;
	IStatObj* geometry = binding ? binding->GetIStatObj() : nullptr;
	const bool hasMagazineMesh = geometry && !geometry->IsDefaultObject();
	const Vec3 magazineGrip = hasMagazineMesh ? geometry->GetAABB().GetCenter() : rig->magazineGrip;
	const Vec3 socketGrip = socket * magazineGrip;
	const float boltBase = weapon->HasVRChamberedRound(*mode) ? 0.f : rig->emptyBolt;
	if (interaction.side < 0)
	{
		const QuatT handle = live->GetAbsJointByID(handleId);
		const Vec3 right = receiver.q.GetColumn2();
		const float across = (hand - receiver.t).Dot(right);
		const int approach = rightLever ? 1 : (fabs_tpl(across) < 0.005f ? side : (across > 0.f ? 1 : 0));
		const bool mirror = profileIndex == ScarProfile && approach == 1;
		Vec3 indexContact, pinkyContact;
		GetClosedHandContacts(side, indexContact, pinkyContact);
		const Vec3 fingerAxis = (pinkyContact - indexContact).GetNormalized();
		const Vec3 acrossFist = controllerWrist.q * fingerAxis;
		const Vec3 outward = approach == 1 ? right : -right;
		// The edge facing the receiver selects the grip. When the palm is
		// vertical, the usual upright controller has the pinky below the index.
		const float roll = acrossFist.Dot(outward);
		const bool crossed = profileIndex == ScarProfile && side != approach;
		const bool pinky = crossed || (fabs_tpl(roll) < 0.25f ? acrossFist.Dot(receiver.q.GetColumn1()) > 0.f : roll < 0.f);
		// DSG1 uses the FY71 roll selection with a closed fist even for right index contact.
		const bool fist = !smg && (pinky || (isFY71 && side == 0) || profileIndex == Dsg1Profile);
		const float magazineDistance = hasMagazineMesh ? MagazineDistance(*geometry, socket, hand)
			: hand.GetDistance(socketGrip);
		Vec3 boltFinger = hand;
		if (isFY71 && !fist && rig->gripSamplesReady)
		{
			ISkeletonPose* gripPose = rig->boltPose->GetISkeletonPose();
			const int wrist = gripPose ? FindReloadJoint(*gripPose, "hand_R") : -1;
			const int finger = gripPose ? FindReloadJoint(*gripPose, "indexfinger_R04") : -1;
			if (wrist >= 0 && finger >= 0)
			{
				const Vec3 tip = (gripPose->GetAbsJointByID(wrist).GetInverted()
					* gripPose->GetAbsJointByID(finger)).t;
				boltFinger = controllerWrist * tip;
			}
		}
		QuatT restingWrist = handle * rig->boltToWrist[smg ? side : profile.boltSourceHand];
		if (mirror)
			restingWrist = receiver * MirrorScarPose(receiver.GetInverted() * restingWrist);
		float boltDistance = rightLever ? DistanceToSegment(handle.t, hand, boltFinger)
			: min(hand.GetDistance(handle.t), controllerWrist.t.GetDistance(restingWrist.t));
		if (fist)
		{
			const int tab = rightLever ? handleId : FindReloadJoint(*live, "lever_handle");
			if (tab >= 0)
			{
				const Vec3 point = live->GetAbsJointByID(tab) * LeverTab(profileIndex);
				const Vec3 contact = controllerWrist * (pinky ? pinkyContact : indexContact);
				boltDistance = min(boltDistance, contact.GetDistance(point));
			}
		}
		const float magazineRadius = hasMagazineMesh ? 0.045f : 0.085f;
		const float boltRadius = rightLever ? 0.065f : 0.095f;
		CryLogAlways("[VR reload %s zones] hand=%d magazine=%.3f limit=%.3f mesh=%d lever=%.3f limit=%.3f seated=%d",
			profile.weapon, side, magazineDistance, magazineRadius, hasMagazineMesh ? 1 : 0,
			boltDistance, boltRadius, weapon->HasVRMagazine() ? 1 : 0);
		const bool nearMagazine = !smg && weapon->HasVRMagazine() && magazineDistance < magazineRadius;
		const bool nearBolt = boltDistance < boltRadius;
		if (nearMagazine && (!rightLever || !nearBolt || magazineDistance / magazineRadius <= boltDistance / boltRadius))
		{
			interaction.gesture = ReloadGesture::Extract;
			interaction.ejectHeld = true;
			startEjector(false);
			PlayReloadSound(*weapon, profile.grabClip);
		}
		else if (!weapon->HasVRMagazine() && weapon->GetInventoryAmmoCount(mode->GetAmmoType()) > 0
			&& GetWorldControllerTransform(side).GetTranslation().GetDistance(pouchCenter) <= pouchGrabRadius)
		{
			// The SMG insertion uses the same sampler as the pouch grip.
			if (smg && !SampleGripAnimation(*rig->magazinePose, profile.magazinePhase))
				return;
			interaction.gesture = ReloadGesture::HeldMagazine;
			interaction.inserting = true;
			interaction.directionDepth = magazineTravel;
		}
		else if (nearBolt)
		{
			// Lock the side and pose for the whole pull, including the return.
			interaction.gesture = ReloadGesture::Bolt;
			interaction.mirrorBolt = mirror;
			if (fist)
			{
				interaction.boltGrip = pinky ? BoltGrip::PinkyFist : BoltGrip::IndexFist;
				interaction.fistContact = pinky ? pinkyContact : indexContact;
				const Vec3 axis = pinky ? -outward : outward;
				// For a crossed reach the pinky may initially point directly
				// away from the tab. Roll around the wrist instead of flipping the arm.
				Quat orientation = controllerWrist.q;
				if (crossed && roll > 0.f)
					orientation = orientation * Quat::CreateRotationX(gf_PI);
				interaction.wrist.q = Quat::CreateRotationV0V1(orientation * fingerAxis, axis) * orientation;
			}
			CryLogAlways("[VR reload %s] bolt hand=%d side=%d grip=%s roll=%.2f", profile.weapon,
				side, approach, fist ? (pinky ? "pinky" : "index fist") : "stock", roll);
		}
		else
		{
			updatePouch();
			return;
		}

		interaction.weapon = weapon->GetEntityId();
		interaction.fireMode = mode;
		interaction.ammo = mode->GetAmmoType();
		interaction.side = side;
		interaction.start = hand;
		interaction.boltStart = boltBase;
		interaction.boltProgress = boltBase;
		interaction.boltSoundExtreme = boltBase * rig->boltTravel;
		ReloadPulse(side, 0.30f);
	}
	updatePouch();

	const bool handlingMagazine = interaction.IsHandlingMagazine();
	if (!down[side] && !handlingMagazine && interaction.gesture != ReloadGesture::BoltRelease)
	{
		if (interaction.gesture == ReloadGesture::Bolt && interaction.boltSoundBack)
			PlayReloadSound(*weapon, profile.boltForward);
		if (interaction.gesture == ReloadGesture::Bolt && returnSeconds > 0.f && interaction.boltProgress > 0.f)
		{
			interaction.gesture = ReloadGesture::BoltRelease;
			return;
		}
		if (interaction.gesture == ReloadGesture::Bolt && interaction.reachedRear)
			mode->FeedVRRound();
		if (interaction.gesture == ReloadGesture::Bolt && interaction.boltFoldActive && interaction.boltPoseProgress > 0.f)
			interaction.gesture = ReloadGesture::BoltRelease;
		else
		{
			CancelManualReload();
			updatePouch();
			return;
		}
	}

	if (handlingMagazine)
	{
		const bool extracting = interaction.gesture == ReloadGesture::Extract;
		const bool smgInsert = interaction.gesture == ReloadGesture::InsertSmgMagazine;
		bool seating = smgInsert || interaction.gesture == ReloadGesture::Seating;
		const float dt = gEnv->pTimer->GetFrameTime();
		QuatT part = socket;
		float depth = 0.f;
		bool canSeat = true;
		QuatT grip = magazineToWrist;
		if (smgInsert)
		{
			const float duration = smgApproachSeconds + rig->reloadClipDuration * (smgInsertEnd - smgInsertStart);
			interaction.seatProgress = min(1.f, interaction.seatProgress + dt / duration);
			const float elapsed = interaction.seatProgress * duration;
			const float phase = min(smgInsertEnd, smgInsertStart + max(0.f, elapsed - smgApproachSeconds) / rig->reloadClipDuration);
			ISkeletonPose* sample = rig->magazinePose->GetISkeletonPose();
			const int mag = sample ? FindReloadJoint(*sample, profile.magazineJoint) : -1;
			if (mag < 0 || !SampleGripAnimation(*rig->magazinePose, phase))
			{
				CancelManualReload();
				return;
			}
			const float t = min(1.f, elapsed / smgApproachSeconds);
			const float blend = t * t * (3.f - 2.f * t);
			part = receiver * QuatT::CreateNLerp(interaction.seatOffset, sample->GetRelJointByID(mag), blend);
			grip = QuatT::CreateNLerp(magazineToWrist, SupportWristOnPart(*sample, mag, side), blend);
		}
		else if (seating)
		{
			interaction.seatProgress = min(1.f, interaction.seatProgress + dt / magazineSeatSeconds);
			part = SeatingMagazine(socket, hook, interaction.seatDepth, interaction.seatOffset, interaction.seatProgress);
		}
		else if (extracting)
		{
			depth = clamp_tpl(MagazineDepth(hand - interaction.start, socket, isFY71), 0.f, magazineTravel);
			// Feeding stops before the catch clears. Transfer the rounds only once,
			// even if the player rocks the magazine back and forth along the guide.
			if (depth >= feedCutoffDepth - depthEpsilon && interaction.removedRounds < 0
				&& !mode->RemoveVRMagazine(interaction.removedRounds))
			{
				CancelManualReload();
				return;
			}
			if (depth >= magazineDropDepth - depthEpsilon && interaction.ejectHeld)
			{
				interaction.ejectHeld = false;
				PlayReloadSound(*weapon, profile.clipOut);
				ReloadPulse(side, 0.45f);
			}
			part = GuidedMagazine(socket, hook, depth);
		}
		else if (smg)
		{
			part = controllerWrist * wristToMagazine;
			canSeat = false;
			if (AtSmgMagazineWell(part, socket))
			{
				interaction.gesture = ReloadGesture::InsertSmgMagazine;
				seating = true;
				interaction.seatOffset = receiver.GetInverted() * part;
				interaction.seatProgress = 0.f;
			}
		}
		else
		{
			const QuatT freePart = controllerWrist * interaction.controllerToWrist * wristToMagazine;
			const Vec3 freeGrip = freePart * magazineGrip;
			const Vec3 fromSocket = freeGrip - socketGrip;
			depth = MagazineDepth(fromSocket, socket, isFY71);
			const float lateral = sqrtf(max(0.f, fromSocket.GetLengthSquared() - depth * depth));
			const float rotationMatch = fabs_tpl(freePart.q.w * socket.q.w + freePart.q.v.Dot(socket.q.v));
			if (interaction.aligned)
				interaction.aligned = depth < magazineSeatDepth + magazineTravel + 0.01f
					&& fromSocket.GetLength() < releaseRadius && lateral < 0.105f;
			else
				interaction.aligned = depth < magazineSeatDepth + magazineTravel
					&& fromSocket.GetLength() < insertionRadius && lateral < 0.09f && rotationMatch > 0.65f;

			if (!interaction.aligned && interaction.removedRounds >= 0)
				interaction.controllerToWrist = QuatT::CreateNLerp(interaction.controllerToWrist, QuatT(IDENTITY), 1.f - expf(-18.f * dt));
			interaction.alignment += ((interaction.aligned ? 1.f : 0.f) - interaction.alignment) * (1.f - expf(-30.f * dt));
			const QuatT projected = GuidedMagazine(socket, hook, max(0.f, depth));
			part = QuatT::CreateNLerp(freePart, projected, interaction.alignment);
			part.t = freeGrip * (1.f - interaction.alignment)
				+ (projected * magazineGrip) * interaction.alignment - part.q * magazineGrip;
			canSeat = interaction.aligned && rotationMatch > 0.65f && depth >= -0.075f && lateral < 0.075f;
		}
		if (!skinned && !PrepareReloadMagazineModel(m_reloadMagazineModel, mesh, weapon->GetEntity()->GetWorldPos()))
		{
			CancelManualReload();
			return;
		}
		interaction.magazineInWeapon = part;
		interaction.wrist = part * grip;
		if (seating)
		{
			if (interaction.seatProgress < 1.f)
				return;
			if (mode->SeatVRMagazine(interaction.removedRounds))
			{
				interaction.gesture = ReloadGesture::Seated;
				startEjector(true);
				if (profileIndex != Dsg1Profile)
					PlayReloadSound(*weapon, profile.clipIn);
				if (IEntity* entity = gEnv->pEntitySystem->GetEntity(m_reloadMagazineModel))
					entity->Hide(true);
			}
			else
			{
				DropReloadMagazine(weaponInPlayer, droppedMesh, isFY71, support);
				CancelManualReload();
			}
			return;
		}

		TrackMagazineDirection(depth, interaction.directionDepth, interaction.inserting);
		if (canSeat && ShouldSeatMagazine(depth, interaction.inserting, down[side])
			&& (!extracting || interaction.removedRounds >= 0))
		{
			interaction.gesture = ReloadGesture::Seating;
			// The first impact in the DSG1 event is at 150 ms, the latch at 250 ms.
			// Start on the impact so the latch coincides with the 100 ms seat.
			if (profileIndex == Dsg1Profile)
				PlayReloadSound(*weapon, profile.clipIn, 150);
			interaction.ejectHeld = false;
			interaction.seatDepth = max(0.f, depth);
			interaction.seatOffset = GuidedMagazine(socket, hook, interaction.seatDepth).GetInverted() * part;
		}
		else if (!down[side])
		{
			if (!extracting || interaction.removedRounds >= 0)
				DropReloadMagazine(weaponInPlayer, droppedMesh, isFY71, side);
			CancelManualReload();
			updatePouch();
		}
		else if (extracting && depth >= magazineTravel)
		{
			interaction.gesture = ReloadGesture::HeldMagazine;
			// Track the controller's actual pull, including any travel beyond
			// the guide in this frame, even when the mesh follows the FY71 arc.
			const Vec3 pull = hand - interaction.start;
			const Vec3 path = isFY71 ? MagazinePull(pull, socket) : Vec3(0.f, 0.f, pull.z);
			QuatT tracked = part;
			tracked.t = socketGrip + path - part.q * magazineGrip;
			interaction.directionDepth = path.GetLength();
			interaction.controllerToWrist = controllerWrist.GetInverted() * tracked * magazineToWrist;
			interaction.aligned = true;
			interaction.alignment = 1.f;
		}
	}
	else if (interaction.gesture == ReloadGesture::Bolt || interaction.gesture == ReloadGesture::BoltRelease)
	{
		const bool releasing = interaction.gesture == ReloadGesture::BoltRelease;
		if (smg && !interaction.boltPullReady)
		{
			const float seconds = rig->reloadClipDuration * (smgGripEnd - smgGripStart);
			if (!pressed[side])
				interaction.boltPoseProgress = min(1.f, interaction.boltPoseProgress + gEnv->pTimer->GetFrameTime() / seconds);
			const float phase = smgGripStart + (smgGripEnd - smgGripStart) * interaction.boltPoseProgress;
			if (!SampleGripAnimation(*rig->boltPose, phase))
			{
				CancelManualReload();
				return;
			}
			if (interaction.boltPoseProgress < 1.f)
				return;
		}
		const bool foldable = profileIndex == ScarProfile && rig->gripSamplesReady
			&& rig->reloadClipDuration > 0.f;
		if (foldable)
		{
			const float duration = max(0.001f, rig->reloadClipDuration * (scarBoltFoldEnd - scarBoltFoldStart));
			const float direction = releasing ? -1.f : 1.f;
			const float previousFold = interaction.boltPoseProgress;
			interaction.boltPoseProgress = clamp_tpl(interaction.boltPoseProgress + direction * gEnv->pTimer->GetFrameTime() / duration, 0.f, 1.f);
			ISkeletonPose* pose = rig->boltPose->GetISkeletonPose();
			const float phase = scarBoltFoldStart + (scarBoltFoldEnd - scarBoltFoldStart) * interaction.boltPoseProgress;
			if (pose && SampleGripAnimation(*rig->boltPose, phase))
			{
				interaction.boltFoldActive = true;
				constexpr float soundFold = (0.67842f - scarBoltFoldStart) / (scarBoltFoldEnd - scarBoltFoldStart);
				if (previousFold < soundFold && interaction.boltPoseProgress >= soundFold)
					PlayReloadSound(*weapon, profile.unfoldHandle);
				if (!releasing && interaction.boltPoseProgress >= 1.f && !interaction.boltFoldEndLogged)
				{
					CryLogAlways("[VR reload SCAR] bolt fold reached phase %.5f", phase);
					interaction.boltFoldEndLogged = true;
				}
			}
			if (releasing && interaction.boltPoseProgress <= 0.f)
			{
				CancelManualReload();
				updatePouch();
				return;
			}
		}
		if (!releasing && (!foldable || interaction.boltPoseProgress >= 1.f))
		{
			if (!interaction.boltPullReady)
			{
				interaction.start = hand;
				interaction.boltPullReady = true;
			}
			const float movement = (hand - interaction.start).Dot(rig->boltAxis);
			interaction.boltProgress = clamp_tpl(interaction.boltStart + movement / rig->boltTravel, 0.f, 1.f);
			PlayReloadSound(*weapon, BoltStrokeSound(profile, interaction.boltProgress * rig->boltTravel,
				interaction.boltSoundExtreme, interaction.boltSoundBack));
			// A bolt already held open still needs a deliberate pull. Latch the
			// rear stop until the bolt returns to battery or the hand releases it.
			if (!interaction.reachedRear && interaction.boltProgress >= 1.f && movement >= 0.025f)
			{
				mode->EjectVRRound();
				interaction.reachedRear = true;
				// Keep the same end stops across repeated strokes, even when
				// the controller overshoots the physical handle.
				interaction.start -= rig->boltAxis * (interaction.boltStart * rig->boltTravel);
				interaction.boltStart = 0.f;
				ReloadPulse(side, 0.45f);
			}
			else if (interaction.reachedRear && interaction.boltProgress <= 0.08f)
			{
				mode->FeedVRRound();
				interaction.reachedRear = false;
				interaction.boltProgress = 0.f;
			}
		}
		if (releasing)
			interaction.boltProgress = weapon->HasVRChamberedRound(*mode) ? 0.f : rig->emptyBolt;
		// Fists and the folding handle are positioned from the final joints below.
		if (!smg && !interaction.boltFoldActive && interaction.boltGrip == BoltGrip::Stock)
		{
			QuatT handle = rig->handle;
			handle.t += rig->boltAxis * (rig->boltTravel * interaction.boltProgress);
			interaction.wrist = handle * rig->boltToWrist[side];
		}
	}
}

void VRManager::PostProcessManualReload(CWeapon& weapon, ICharacterInstance& character)
{
	if (UsesIndependentPistolGrip(weapon))
	{
		if (weapon.UsesVRManualReload())
			PostProcessPistol(weapon, *character.GetISkeletonPose());
		return;
	}
	if (weapon.UsesVRPump())
	{
		PostProcessShotgun(weapon, *character.GetISkeletonPose());
		return;
	}
	const int index = GetProfileIndex(weapon);
	if (index < 0 || gEnv->bMultiplayer)
		return;
	const bool active = m_manualReload.weapon == weapon.GetEntityId();
	const ReloadProfile& profile = profiles[index];
	const bool handling = active && m_manualReload.IsHandlingMagazine();
	if (!profile.SkinnedMagazine())
		weapon.SetVRMagazineVisibility(character, !weapon.HasVRMagazine()
			|| (active && m_manualReload.gesture == ReloadGesture::Extract));

	// Place the separate mesh with the same FP transform as the wrist IK.
	if (!profile.SkinnedMagazine() && handling)
	{
		if (IEntity* magazine = gEnv->pEntitySystem->GetEntity(m_reloadMagazineModel))
			ShowReloadMagazine(*magazine, weapon.GetEntity()->GetSlotWorldTM(CItem::eIGS_FirstPerson)
				* Matrix34(m_manualReload.magazineInWeapon));
	}

	if (!weapon.UsesVRManualReload() || !m_reloadRigs[index].ready)
		return;
	const ReloadRig& rig = m_reloadRigs[index];
	ISkeletonPose* skeleton = character.GetISkeletonPose();
	IFireMode* mode = weapon.GetFireMode(weapon.GetCurrentFireMode());
	if (profile.SkinnedMagazine() && (handling || !weapon.HasVRMagazine()))
	{
		const int mag = FindReloadJoint(*skeleton, profile.magazineJoint);
		const int root = FindReloadJoint(*skeleton, "weapon");
		if (mag >= 0 && root >= 0)
		{
			QuatT part = m_manualReload.magazineInWeapon;
			if (!handling)
			{
				const QuatT toWeapon(weapon.GetEntity()->GetSlotWorldTM(CItem::eIGS_FirstPerson).GetInvertedFast());
				if (m_rifleDrop.weapon == weapon.GetEntityId())
					part = toWeapon * m_rifleDrop.world;
				else if (weapon.GetInventoryAmmoCount(mode->GetAmmoType()) > 0)
				{
					const Matrix34 pouch = GetGrenadePickupTransform();
					QuatT display = QuatT(pouch) * QuatT(skeleton->GetDefaultAbsJointByID(mag).q, Vec3(-0.10f, 0.f, 0.10f));
					display.t -= display.q * rig.magazineGrip;
					part = toWeapon * display;
				}
				else
				{
					const Matrix34 view = gEnv->pSystem->GetViewCamera().GetMatrix();
					part.t = toWeapon * (view.GetTranslation() - view.GetColumn1());
				}
			}
			skeleton->SetPostProcessQuat(mag, skeleton->GetAbsJointByID(root).GetInverted() * part);
		}
	}
	if (rig.ejectWeapon == weapon.GetEntityId())
	{
		ISkeletonPose* sample = rig.ejectPose->GetISkeletonPose();
		const int source = FindReloadJoint(*sample, profile.ejectJoint);
		const int target = FindReloadJoint(*skeleton, profile.ejectJoint);
		if (source >= 0 && target >= 0)
			skeleton->SetPostProcessQuat(target, sample->GetRelJointByID(source));
	}
	const bool held = active && (m_manualReload.gesture == ReloadGesture::Bolt
		|| m_manualReload.gesture == ReloadGesture::BoltRelease);
	const float travel = held ? m_manualReload.boltProgress : rig.emptyBolt;
	if (!held && (travel <= 0.f || weapon.HasVRChamberedRound(*mode)))
		return;
	const bool mirrored = held && m_manualReload.mirrorBolt;
	const bool fist = held && m_manualReload.boltGrip != BoltGrip::Stock;
	ISkeletonPose* fold = held && index == ScarProfile && m_manualReload.boltFoldActive
		? rig.boltPose->GetISkeletonPose() : nullptr;
	Vec3 pullLocal(ZERO);
	if (fold)
	{
		// SCAR copies the entire lever chain below "weapon", but the clip
		// also moves "weapon" itself. Rebase the grip onto this frame's rifle.
		const int root = FindReloadJoint(*skeleton, "weapon");
		const int sampleRoot = FindReloadJoint(*fold, "weapon");
		const int handle = FindReloadJoint(*fold, "lever_handle");
		const int hand = FindReloadJoint(*fold, "hand_L");
		const int moving = FindReloadJoint(*fold, profile.boltJoints[rig.boltMovingIndex]);
		const int parent = moving >= 0 ? fold->GetParentIDByID(moving) : -1;
		if (root < 0 || sampleRoot < 0 || handle < 0 || hand < 0 || parent < 0)
			return;

		const QuatT receiver = skeleton->GetAbsJointByID(root);
		const QuatT toReceiver = fold->GetAbsJointByID(sampleRoot).GetInverted();
		const auto liveJoint = [&](int id)
		{
			const QuatT local = toReceiver * fold->GetAbsJointByID(id);
			return receiver * (mirrored ? MirrorScarPose(local) : local);
		};
		const Vec3 pull = rig.boltAxis * (rig.boltTravel * travel);
		pullLocal = liveJoint(parent).q.GetInverted() * pull;
		if (fist)
			m_manualReload.wrist.t = liveJoint(handle) * scarTab - m_manualReload.wrist.q * m_manualReload.fistContact;
		else
			m_manualReload.wrist = liveJoint(hand);
		m_manualReload.wrist.t += pull;
	}
	for (int i = 0; i < 4; ++i)
	{
		const int id = FindReloadJoint(*skeleton, profile.boltJoints[i]);
		if (id < 0)
			continue;
		const auto& joint = rig.boltJoints[i];
		QuatT pose = held ? QuatT::CreateNLerp(joint.closed, joint.rear, travel) : joint.empty;
		if (fold)
		{
			const int sample = FindReloadJoint(*fold, profile.boltJoints[i]);
			if (sample < 0)
				continue;
			pose = fold->GetRelJointByID(sample);
			if (mirrored)
				pose = MirrorScarPose(pose);
			if (i == rig.boltMovingIndex)
				pose.t += pullLocal;
		}
		else if (index == SmgProfile && held && m_manualReload.gesture == ReloadGesture::Bolt)
		{
			ISkeletonPose& sample = *rig.boltPose->GetISkeletonPose();
			const int lever = FindReloadJoint(sample, profile.boltJoints[i]);
			const int parent = skeleton->GetParentIDByID(id);
			if (lever >= 0 && parent >= 0)
				m_manualReload.wrist = skeleton->GetAbsJointByID(parent) * pose
					* SupportWristOnPart(sample, lever, m_manualReload.side);
		}
		else if (fist && i == rig.boltJointIndex)
		{
			const int parent = skeleton->GetParentIDByID(id);
			if (parent >= 0)
			{
				const QuatT handle = skeleton->GetAbsJointByID(parent) * pose;
				m_manualReload.wrist.t = handle * LeverTab(index)
					- m_manualReload.wrist.q * m_manualReload.fistContact;
			}
		}
		skeleton->SetPostProcessQuat(id, pose);
	}
}

bool VRManager::GetManualReloadWrist(CWeapon& weapon, int side, QuatT& wrist) const
{
	if (m_shotgunRig.pumpHandWeapon == weapon.GetEntityId() && side == GetHandSide(OFF_HAND))
	{
		wrist = m_shotgunRig.pumpWrist;
		return true;
	}
	const auto& interaction = m_manualReload;
	if (interaction.weapon != weapon.GetEntityId() || interaction.side != side
		|| interaction.gesture == ReloadGesture::Seating || interaction.gesture == ReloadGesture::Seated
		|| (interaction.gesture == ReloadGesture::BoltRelease && !interaction.boltFoldActive))
		return false;
	wrist = (interaction.gesture == ReloadGesture::HeldShell
		|| (interaction.gesture == ReloadGesture::HeldMagazine && UsesIndependentPistolGrip(weapon)))
		? QuatT(weapon.GetEntity()->GetWorldTM().GetInvertedFast()) * interaction.heldWristWorld
		: interaction.wrist;
	return true;
}

bool VRManager::ApplyManualReloadFingers(CWeapon& weapon, int side, ISkeletonPose& skeleton)
{
	const auto& interaction = m_manualReload;
	if (interaction.weapon != weapon.GetEntityId() || interaction.side != side
		|| interaction.gesture == ReloadGesture::Seating || interaction.gesture == ReloadGesture::Seated)
		return false;
	const bool pistol = UsesIndependentPistolGrip(weapon);
	if (interaction.gesture == ReloadGesture::BoltRelease && !interaction.boltFoldActive)
		return false;
	if (pistol || interaction.gesture == ReloadGesture::HeldShell || interaction.gesture == ReloadGesture::InsertShell)
	{
		if (pistol && IsVRBoltHeld() && !m_pistolRig.hasSlidePose)
		{
			ApplyHandPose(side, &skeleton, 0.6f);
			return true;
		}
		ISkeletonPose* source = !pistol ? m_shotgunRig.shellPose->GetISkeletonPose()
			: (IsVRBoltHeld() ? m_pistolRig.slidePose : m_pistolRig.magazinePose)->GetISkeletonPose();
		if (side == 0)
			return ApplyStockHandFingers(0, skeleton, *source);
		ApplyMirroredHandFingers(0, *source, skeleton);
		return true;
	}
	const int profileIndex = GetProfileIndex(weapon);
	if (profileIndex < 0)
		return false;
	auto& rig = m_reloadRigs[profileIndex];
	const bool bolt = interaction.gesture == ReloadGesture::Bolt || interaction.gesture == ReloadGesture::BoltRelease;
	if (bolt && interaction.boltGrip != BoltGrip::Stock)
	{
		ApplyHandPose(side, &skeleton, 1.f);
		return true;
	}
	ISkeletonPose* source = (bolt ? rig.boltPose : rig.magazinePose)->GetISkeletonPose();
	const int sourceSide = bolt ? profiles[profileIndex].boltSourceHand : 0;
	if (side == sourceSide)
		return ApplyStockHandFingers(sourceSide, skeleton, *source);
	ApplyMirroredHandFingers(sourceSide, *source, skeleton);
	return true;
}
