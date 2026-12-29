#include "StdAfx.h"
#include "VRManager.h"

#include "AmmoParams.h"
#include "Game.h"
#include "GameCVars.h"
#include "IRenderAuxGeom.h"
#include "ISound.h"
#include "OffHand.h"
#include "OpenXRRuntime.h"
#include "Player.h"
#include "Throw.h"
#include "VRRenderer.h"
#include "WeaponSystem.h"

namespace
{
	constexpr float GrenadeGrabRadius = 0.17f;
	constexpr float StillHandSpeed = 0.28f;
	constexpr float FullThrowHandSpeed = 3.2f;

	COffHand* GetOffHand(CPlayer* player)
	{
		return player ? static_cast<COffHand*>(player->GetWeaponByClass(CItem::sOffHandClass)) : nullptr;
	}

	void PlayGrenadeSound(const char* event, const Vec3& position, float volume)
	{
		_smart_ptr<ISound> sound = gEnv->pSoundSystem->CreateSound(event, FLAG_SOUND_DEFAULT_3D);
		if (!sound)
			return;
		sound->SetPosition(position);
		sound->SetSemantic(eSoundSemantic_Weapon);
		sound->Play(volume);
	}

	Vec3 GetThrowVelocity(const Vec3& handVelocity, float maxSpeed, const Vec3* aim)
	{
		const float speed = handVelocity.GetLength();
		if (speed <= StillHandSpeed)
			return Vec3(ZERO);

		Vec3 direction = handVelocity / speed;
		if (aim)
		{
			// A side throw keeps its direction. Blend into guidance over the edge of the cone.
			const float t = clamp_tpl((direction.Dot(*aim) - 0.55f) / (0.87f - 0.55f), 0.f, 1.f);
			direction = Vec3::CreateLerp(direction, *aim, t * t * (3.f - 2.f * t)).GetNormalizedSafe(direction);
		}

		const float strength = clamp_tpl((speed - StillHandSpeed) / (FullThrowHandSpeed - StillHandSpeed), 0.f, 1.f);
		return direction * (maxSpeed * strength * (1.55f - 0.55f * strength));
	}

	float GetGrenadeRadius(const SAmmoParams& ammo)
	{
		return ammo.pParticleParams ? ammo.pParticleParams->size * 0.5f : 0.06f;
	}

	bool SweepGrenade(const Vec3& from, const Vec3& delta, float radius, IPhysicalEntity* skip, float& distance)
	{
		return VRPhysics::SweepSphere(from, delta, radius, &skip, skip ? 1 : 0, distance);
	}

	unsigned int PredictGrenadeArc(const Vec3& origin, Vec3 velocity, const SAmmoParams& ammo, float flightTime, IPhysicalEntity* skip,
		Vec3* points, unsigned int capacity)
	{
		const pe_params_particle* particle = ammo.pParticleParams;
		const Vec3 worldGravity = gEnv->pPhysicalWorld->GetPhysVars()->gravity;
		const Vec3 airGravity = particle && !is_unused(particle->gravity) ? particle->gravity : worldGravity;
		constexpr float step = 0.04f;
		const float radius = GetGrenadeRadius(ammo);
		Vec3 position = origin;
		points[0] = origin;
		unsigned int count = 1;
		for (float time = 0.f; count < capacity && time < flightTime; time += step)
		{
			const float dt = min(step, flightTime - time);
			const bool underwater = particle && position.z < gEnv->p3DEngine->GetWaterLevel(&position);
			const Vec3 gravity = underwater && !is_unused(particle->waterGravity) ? particle->waterGravity : airGravity;
			const float resistance = !particle ? 0.f : underwater ? particle->kWaterResistance : particle->kAirResistance;
			const Vec3 acceleration = gravity - (is_unused(resistance) ? 0.f : resistance) * velocity;
			const Vec3 delta = (velocity + acceleration * (0.5f * dt)) * dt;
			float hitDistance;
			if (SweepGrenade(position, delta, radius, skip, hitDistance))
			{
				points[count++] = position + delta.GetNormalizedSafe() * hitDistance;
				break;
			}
			position += delta;
			velocity += acceleration * dt;
			points[count++] = position;
		}
		return count;
	}
}

bool VRManager::IsHandHoldingWeapon(int side) const
{
	CPlayer* player = GetLocalPlayer();
	if (!player)
		return false;
	CWeapon* weapon = player->GetWeapon(player->GetCurrentItemId());
	if (weapon && UsesIndependentPistolGrip(*weapon))
	{
		const CWeapon* pistol = GetHeldPistol(side);
		return side == GetPistolSupportHand() || (pistol && !IsWeaponHeldOnlyByOffHand(pistol->GetEntityId()));
	}

	if (side == GetHandSide(WEAPON_HAND))
		return IsMainHandGrippingWeapon() && m_grippedWeapon == player->GetCurrentItemId();

	if (IsOffHandGrabbingWeapon())
		return true;
	return IsMainHandGrippingWeapon() && weapon && weapon->IsDualWield();
}

Vec3 VRManager::SampleGrenadeHand(int side)
{
	const double now = gXR->GetNextFrameDisplayTime() * 1e-9;
	const Vec3 position = gXR->GetInput()->GetRawControllerPosition(side);
	// Rotate tracking-space motion at release. Stick locomotion and snap turns add no hand velocity.
	const Matrix33 trackingToWorld = Matrix33(GetBaseVRTransform(true)) * GetReferenceTransform();
	if (m_grenadeSampleCount > 0)
	{
		const double elapsed = now - m_grenadeSamples[m_grenadeSampleCount - 1].time;
		if (elapsed == 0.0)
			return trackingToWorld * m_grenadeTrackingVelocity;
		if (elapsed < 0.0 || elapsed > 0.1)
			m_grenadeSampleCount = 0;
	}

	int first = 0;
	while (first < m_grenadeSampleCount && (now - m_grenadeSamples[first].time > 0.075
		|| m_grenadeSampleCount - first == int(std::size(m_grenadeSamples))))
		++first;
	for (int i = first; i < m_grenadeSampleCount; ++i)
		m_grenadeSamples[i - first] = m_grenadeSamples[i];
	m_grenadeSampleCount -= first;
	m_grenadeSamples[m_grenadeSampleCount++] = { position, now };

	Vec3 weightedMotion(ZERO);
	float weightedTime = 0.f;
	for (int i = 1; i < m_grenadeSampleCount; ++i)
	{
		const auto& a = m_grenadeSamples[i - 1];
		const auto& b = m_grenadeSamples[i];
		const float weight = 1.f - float(now - b.time) / 0.075f;
		weightedMotion += (b.position - a.position) * weight;
		weightedTime += float(b.time - a.time) * weight;
	}
	m_grenadeTrackingVelocity = weightedTime >= 0.004f ? weightedMotion / weightedTime : Vec3(ZERO);
	return trackingToWorld * m_grenadeTrackingVelocity;
}

void VRManager::UpdateGrenadeAim(int side, const Vec3& aimPosition, const Vec3& shoulder, const Vec3& gaze)
{
	const Vec3 arm = aimPosition - shoulder;
	m_grenadeAimDirection = arm.GetNormalizedSafe(gaze);
	const float alignment = m_grenadeAimActive ? 0.47f : 0.63f;
	m_grenadeAimActive = !IsHandHoldingWeapon(side)
		&& arm.len2() >= sqr(m_grenadeAimActive ? 0.34f : 0.42f)
		&& m_grenadeAimDirection.Dot(gaze) >= alignment;
}

bool VRManager::CanCycleGrenade(int side) const
{
	return IsHoldingGrenade(side) && !m_grenadeArmed && m_grenadeNearby[side];
}

void VRManager::CycleGrenade(int side)
{
	COffHand* offHand = GetOffHand(GetLocalPlayer());
	if (!offHand || !CanCycleGrenade(side))
		return;

	const int mode = offHand->FindVRGrenadeMode(true);
	if (mode != m_heldGrenadeMode && offHand->SelectVRGrenadeMode(mode))
		m_heldGrenadeMode = mode;
}

void VRManager::PauseGrenadeInput()
{
	DetachGrenadeFromHand();
	m_grenadeNearby[0] = m_grenadeNearby[1] = false;
	m_grenadeAimActive = false;
	m_grenadeSampleCount = 0;
	m_lastGrenadeSwing = -1.0;
	m_grenadeTriggerReady = false;
	m_grenadeArcCount = 0;
	m_grenadeReleaseHand = -1;
	if (IEntity* entity = gEnv->pEntitySystem->GetEntity(m_grenadeModel))
		entity->Hide(true);
}

void VRManager::ResetGrenadeGrip()
{
	PauseGrenadeInput();
	m_grenadeGripCharacter = nullptr;
	m_grenadeHand = -1;
	m_grenadeHandMountValid = false;
	m_heldGrenadeMode = -1;
	m_grenadeArmed = false;
	if (m_grenadeModel)
		gEnv->pEntitySystem->RemoveEntity(m_grenadeModel);
	m_grenadeModel = 0;
	m_grenadeModelMode = -1;
}

Matrix34 VRManager::GetGrenadePickupTransform() const
{
	const Matrix34 base = GetBaseVRTransform(true);
	Vec3 headOffset = GetHmdOffset();
	headOffset.z = gXR->GetHmdTransform().GetTranslation().z;
	const Matrix33 body = Matrix33(base) * Matrix33::CreateRotationZ(GetHmdYawOffset());
	const float beltDrop = clamp_tpl(headOffset.z * 0.40f, 0.43f, 0.66f);
	const float inventoryDistance = clamp_tpl(g_pGameCVars->vr_inventory_distance, 0.05f, 0.50f);
	Matrix34 pickup(body);
	pickup.SetTranslation(base.TransformPoint(headOffset) + body * Vec3(0, inventoryDistance, 0.07f - beltDrop));
	return pickup;
}

void VRManager::UpdateGrenadeGrip(CPlayer* player, const bool (&gripDown)[2], const bool (&gripPressed)[2], const bool (&triggerDown)[2])
{
	m_grenadeArcCount = 0;
	COffHand* offHand = GetOffHand(player);
	if (!offHand || !player->CanUseVRWeaponSlots() || gEnv->bMultiplayer)
	{
		if (m_grenadeHand >= 0 || m_grenadeModel || m_grenadeGripCharacter)
			ResetGrenadeGrip();
		return;
	}
	if (m_grenadeOwner != player->GetEntityId())
	{
		ResetGrenadeGrip();
		m_grenadeOwner = player->GetEntityId();
	}

	if (!gXR->ArePosesValid() || !gVRRenderer->ShouldRenderVR() || gEnv->pConsole->IsOpened()
		|| offHand->GetOffHandState() != eOHS_INIT_STATE
		|| g_pGame->GetIGameFramework()->GetIViewSystem()->IsPlayingCutScene())
	{
		PauseGrenadeInput();
		return;
	}

	const Matrix34 base = GetBaseVRTransform(true);
	const Matrix44 trackedHead = gXR->GetHmdTransform();
	Vec3 headOffset = GetHmdOffset();
	headOffset.z = trackedHead.GetTranslation().z;
	const Vec3 head = base.TransformPoint(headOffset);
	const Matrix33 body = Matrix33(base) * Matrix33::CreateRotationZ(GetHmdYawOffset());
	const Vec3 gaze = base.TransformVector(GetReferenceTransform() * Matrix33(trackedHead).GetColumn1()).GetNormalizedSafe(Vec3(0, 1, 0));
	const Matrix34 pickupTransform = GetGrenadePickupTransform();
	const Vec3 grabPoint = pickupTransform.GetTranslation();
	const float gameTime = gEnv->pTimer->GetCurrTime();

	if (m_grenadeReleaseHand >= 0)
	{
		const float phase = (gameTime - m_grenadeReleaseStart) / m_grenadeReleaseDuration;
		if (phase >= 1.f || IsHandHoldingWeapon(m_grenadeReleaseHand))
			m_grenadeReleaseHand = -1;
		else
			SampleGrenadeGripAnimation(phase);
	}

	int mode = m_grenadeHand >= 0 ? m_heldGrenadeMode : offHand->FindVRGrenadeMode(false);
	for (int side = 0; side < 2; ++side)
	{
		const bool free = !IsHandHoldingWeapon(side) || !gripDown[side];
		const bool nearby = gXR->GetInput()->HasControllerPose(side) && free && mode >= 0
			&& (m_grenadeHand < 0 || IsHoldingGrenade(side))
			&& GetWorldControllerTransform(side).GetTranslation().GetDistance(grabPoint)
				<= GrenadeGrabRadius + (m_grenadeNearby[side] ? 0.025f : 0.f);
		if (nearby && !m_grenadeNearby[side] && m_grenadeHand < 0)
			gXR->GetInput()->SendHapticEvent(side == 0 ? LEFT_HAND : RIGHT_HAND, 0.035f, 0.3f);
		m_grenadeNearby[side] = nearby;
	}

	for (int side = 0; m_grenadeHand < 0 && side < 2; ++side)
	{
		if (!m_grenadeNearby[side] || !gripPressed[side] || !offHand->SelectVRGrenadeMode(mode))
			continue;
		m_grenadeHand = side;
		m_heldGrenadeMode = mode;
		m_grenadeAimAllowed = !(IsHandHoldingWeapon(1 - side) && gripDown[1 - side]);
		m_grenadeAimActive = false;
		m_grenadeAimDirection = gaze;
		m_grenadeTriggerReady = !triggerDown[side];
		m_grenadeReleaseHand = -1;
		StartGrenadeGripAnimation("select_grenade_left_01");
	}

	if (m_grenadeHand < 0)
	{
		DetachGrenadeFromHand();
		UpdateGrenadeModel(*offHand, mode, pickupTransform);
		return;
	}

	const int side = m_grenadeHand;
	if (!gXR->GetInput()->HasControllerPose(side))
	{
		DetachGrenadeFromHand();
		m_grenadeHandMountValid = false;
		m_grenadeSampleCount = 0;
		m_lastGrenadeSwing = -1.0;
		m_grenadeTriggerReady = false;
		m_grenadeAimActive = false;
		if (IEntity* entity = gEnv->pEntitySystem->GetEntity(m_grenadeModel))
			entity->Hide(true);
		return;
	}

	auto* fireMode = static_cast<CThrow*>(offHand->GetFireMode(m_heldGrenadeMode));
	const SAmmoParams* ammo = fireMode ? g_pGame->GetWeaponSystem()->GetAmmoParams(fireMode->GetAmmoType()) : nullptr;
	if (!ammo || fireMode->OutOfAmmo())
	{
		ResetGrenadeGrip();
		return;
	}

	const int aimSide = 1 - side;
	const Vec3 aimShoulder = head + body * Vec3(aimSide == 0 ? -0.19f : 0.19f, -0.04f, -0.25f);
	const CNanoSuit* suit = player->GetNanoSuit();
	const bool showAim = m_grenadeAimAllowed && suit && gXR->GetInput()->HasControllerPose(aimSide);
	const Vec3 aimPosition = showAim ? GetWorldControllerTransform(aimSide).GetTranslation() : aimShoulder;
	if (showAim)
		UpdateGrenadeAim(aimSide, aimPosition, aimShoulder, gaze);
	else
		m_grenadeAimActive = false;

	const Vec3 handVelocity = SampleGrenadeHand(side);
	Matrix34 hand = GetWorldControllerTransform(side);
	Vec3 grip = hand.GetTranslation();
	hand.SetTranslation(hand.TransformPoint(Vec3(0, 0.075f, 0)));
	SampleGrenadeGripAnimation(1.f);
	bool useMeshPivot = false;
	m_grenadeHandMountValid = false;
	CWeapon* weapon = GetGrenadeHandWeapon();
	IEntity* weaponEntity = weapon ? weapon->GetEntity() : nullptr;
	ICharacterInstance* arms = weaponEntity ? weaponEntity->GetCharacter(CItem::eIGS_FirstPerson) : nullptr;
	ISkeletonPose* armPose = arms ? arms->GetISkeletonPose() : nullptr;
	ISkeletonPose* pose = m_grenadeGripCharacter ? m_grenadeGripCharacter->GetISkeletonPose() : nullptr;
	const char* handTerm = side == 0 ? "hand_L_term" : "hand_R_term";
	if (pose && armPose && armPose->GetJointIDByName(handTerm) >= 0)
	{
		const int wrist = pose->GetJointIDByName("hand_L");
		const int attachment = pose->GetJointIDByName("item_attachment");
		if (wrist >= 0 && attachment >= 0)
		{
			const QuatT anchor = pose->GetAbsJointByID(wrist).GetInverted() * pose->GetAbsJointByID(attachment);
			Matrix34 meshInHand(anchor);
			if (side == 1)
			{
				// Reflect across the palm in wrist space and across the side of the mesh.
				// The grenade's up axis keeps the same orientation relative to the grip.
				meshInHand.SetFromVectors(
					Vec3(-meshInHand.m00, -meshInHand.m10, meshInHand.m20),
					Vec3(meshInHand.m01, meshInHand.m11, -meshInHand.m21),
					Vec3(meshInHand.m02, meshInHand.m12, -meshInHand.m22),
					Vec3(anchor.t.x, anchor.t.y, -anchor.t.z));
			}
			if (anchor.t.len2() < sqr(0.25f))
			{
				const Matrix34 wristWorld = weaponEntity->GetWorldTM() * Matrix34(weapon->CalcHandFromControllerInWeapon(side));
				hand = wristWorld * meshInHand;
				useMeshPivot = true;
				m_grenadeHandMount = meshInHand;
				m_grenadeHandMountValid = true;
			}
		}
	}
	// Match the wrist IK for the fallback mesh and actual release. Leave
	// tracked swing velocity untouched when the hand slides along the gun.
	if (weaponEntity && m_handContact[side].valid)
	{
		const Matrix34& weaponTM = weaponEntity->GetWorldTM();
		const Vec3 palm = weaponTM.GetInvertedFast().TransformPoint(grip);
		const Vec3 offset = weaponTM.TransformVector(ResolvePalmContact(*weapon, side, palm, false) - palm);
		grip += offset;
		hand.AddTranslation(offset);
	}
	Vec3 origin = hand.GetTranslation();
	IPhysicalEntity* ownerPhysics = player->GetEntity()->GetPhysics();
	float wallDistance;
	if (SweepGrenade(grip, origin - grip, GetGrenadeRadius(*ammo), ownerPhysics, wallDistance))
		origin = grip + (origin - grip).GetNormalizedSafe() * max(0.f, wallDistance - 0.01f);
	hand.SetTranslation(origin);
	const float maxThrowSpeed = ammo->speed * fireMode->GetGrenadeSpeedScale(suit);
	const Vec3 velocity = GetThrowVelocity(handVelocity, maxThrowSpeed, m_grenadeAimActive ? &m_grenadeAimDirection : nullptr);

	const bool timedGrenade = ammo->lifetime > 0.f;
	const bool fuseExpired = m_grenadeArmed && timedGrenade && gameTime >= m_grenadeFuseEnd;
	if (!gripDown[side] || fuseExpired)
	{
		if (m_grenadeArmed)
		{
			const float remaining = timedGrenade ? max(0.f, m_grenadeFuseEnd - gameTime) : -1.f;
			if (!offHand->ThrowVRGrenade(m_heldGrenadeMode, origin, fuseExpired ? Vec3(ZERO) : velocity, remaining))
				return;
			if (!fuseExpired)
			{
				m_grenadeReleaseDuration = StartGrenadeGripAnimation("throw_grenade_left_01") / 0.8f;
				if (m_grenadeReleaseDuration > 0.f)
				{
					m_grenadeReleaseHand = side;
					m_grenadeReleaseStart = gameTime;
					SampleGrenadeGripAnimation(0.f);
				}
			}
		}
		m_grenadeHand = -1;
		m_grenadeHandMountValid = false;
		DetachGrenadeFromHand();
		m_heldGrenadeMode = -1;
		m_grenadeArmed = false;
		m_lastGrenadeSwing = -1.0;
		m_grenadeSampleCount = 0;
		UpdateGrenadeModel(*offHand, offHand->FindVRGrenadeMode(false), pickupTransform);
		return;
	}

	if (!triggerDown[side])
		m_grenadeTriggerReady = true;
	else if (m_grenadeTriggerReady && !m_grenadeArmed)
	{
		m_grenadeArmed = true;
		m_grenadeFuseEnd = gameTime + ammo->lifetime;
		m_nextGrenadeTick = gameTime + 0.35f;
		PlayGrenadeSound("sounds/weapons:fraggrenade:frag_pull_pin", origin, 1.f);
		gXR->GetInput()->SendHapticEvent(side == 0 ? LEFT_HAND : RIGHT_HAND, 0.045f, 0.45f);
	}

	if (m_grenadeArmed && timedGrenade && gameTime >= m_nextGrenadeTick)
	{
		const float remaining = m_grenadeFuseEnd - gameTime;
		m_nextGrenadeTick = gameTime + clamp_tpl(remaining * 0.20f, 0.1f, 0.5f);
		PlayGrenadeSound("sounds/weapons:fraggrenade:frag_spoon", origin, 0.35f);
		gXR->GetInput()->SendHapticEvent(side == 0 ? LEFT_HAND : RIGHT_HAND, 0.025f, 0.24f);
	}

	UpdateGrenadeModel(*offHand, m_heldGrenadeMode, hand, useMeshPivot);
	if (showAim)
	{
		const double now = gXR->GetNextFrameDisplayTime() * 1e-9;
		if (m_grenadeArmed && handVelocity.len2() >= sqr(0.48f))
			m_lastGrenadeSwing = now;
		const bool swinging = m_lastGrenadeSwing >= 0.0 && now - m_lastGrenadeSwing < 0.14;
		const float previewSpeed = swinging ? velocity.GetLength() : maxThrowSpeed;
		const Vec3 previewVelocity = m_grenadeAimDirection * previewSpeed;
		float flightTime = timedGrenade ? ammo->lifetime : 4.f;
		if (m_grenadeArmed && timedGrenade)
			flightTime = m_grenadeFuseEnd - gameTime;
		m_grenadeArcCount = PredictGrenadeArc(aimPosition, previewVelocity, *ammo, flightTime, ownerPhysics,
			m_grenadeArc, static_cast<unsigned int>(std::size(m_grenadeArc)));
	}
}

float VRManager::StartGrenadeGripAnimation(const char* name)
{
	if (!m_grenadeGripCharacter)
		m_grenadeGripCharacter = gEnv->pCharacterManager->CreateInstance("objects/weapons/us/frag_grenade/frag_grenade_left.chr");
	if (!m_grenadeGripCharacter)
		return 0.f;

	return StartGripAnimation(*m_grenadeGripCharacter, name);
}

float VRManager::StartGripAnimation(ICharacterInstance& character, const char* name)
{
	IAnimationSet* animations = character.GetIAnimationSet();
	ISkeletonAnim* animation = character.GetISkeletonAnim();
	const int id = animations ? animations->GetAnimIDByName(name) : -1;
	if (!animation || id < 0)
		return 0.f;

	animation->StopAnimationsAllLayers();
	CryCharAnimationParams params(0, CA_MANUAL_UPDATE | CA_FORCE_SKELETON_UPDATE);
	params.m_fTransTime = 0.f;
	if (!animation->StartAnimation(name, nullptr, nullptr, nullptr, params))
		return 0.f;
	return animations->GetDuration_sec(id);
}

void VRManager::SampleGrenadeGripAnimation(float phase)
{
	if (m_grenadeGripCharacter)
		SampleGripAnimation(*m_grenadeGripCharacter, phase);
}

bool VRManager::SampleGripAnimation(ICharacterInstance& character, float phase)
{
	ISkeletonAnim* animation = character.GetISkeletonAnim();
	ISkeletonPose* pose = character.GetISkeletonPose();
	if (!pose || !animation || animation->GetNumAnimsInFIFO(0) == 0)
		return false;

	animation->GetAnimFromFIFO(0, 0).m_fAnimTime = clamp_tpl(phase, 0.f, 1.f);
	const QuatT location(IDENTITY);
	pose->SetForceSkeletonUpdate(7);
	character.SkeletonPreProcess(location, location, gVRRenderer->GetCurrentViewCamera(), 0x55);
	character.SkeletonPostProcess(location, location, nullptr, 0.f, 0x55);
	return true;
}

void VRManager::DetachGrenadeFromHand()
{
	IEntity* entity = gEnv->pEntitySystem->GetEntity(m_grenadeAttachmentWeapon);
	ICharacterInstance* character = entity ? entity->GetCharacter(CItem::eIGS_FirstPerson) : nullptr;
	if (character)
	{
		IAttachmentManager* attachments = character->GetIAttachmentManager();
		if (attachments)
			attachments->RemoveAttachmentByName("vr_grenade_hand");
	}
	m_grenadeAttachmentWeapon = 0;
	m_grenadeAttachmentSide = -1;
}

CWeapon* VRManager::GetGrenadeHandWeapon() const
{
	CPlayer* player = GetLocalPlayer();
	CWeapon* weapon = player ? player->GetWeapon(player->GetCurrentItemId()) : nullptr;
	if (weapon && UsesIndependentPistolGrip(*weapon))
	{
		const int supportHand = GetPistolSupportHand();
		weapon = GetHeldPistol(supportHand == 1 - m_grenadeHand ? m_grenadeHand : 1 - m_grenadeHand);
	}
	else if (weapon && weapon->IsDualWieldMaster() && m_grenadeHand == 0)
	{
		IItem* slave = weapon->GetDualWieldSlave();
		weapon = slave ? static_cast<CWeapon*>(slave->GetIWeapon()) : nullptr;
	}
	return weapon;
}

bool VRManager::AttachGrenadeToHand(IStatObj* model)
{
	CWeapon* weapon = GetGrenadeHandWeapon();
	ICharacterInstance* character = weapon ? weapon->GetEntity()->GetCharacter(CItem::eIGS_FirstPerson) : nullptr;
	IAttachmentManager* attachments = character ? character->GetIAttachmentManager() : nullptr;
	if (!attachments || !m_grenadeHandMountValid)
	{
		DetachGrenadeFromHand();
		return false;
	}

	if (m_grenadeAttachmentWeapon != weapon->GetEntityId() || m_grenadeAttachmentSide != m_grenadeHand)
		DetachGrenadeFromHand();
	IAttachment* attachment = attachments->GetInterfaceByName("vr_grenade_hand");
	if (!attachment)
	{
		attachment = attachments->CreateAttachment("vr_grenade_hand", CA_BONE,
			m_grenadeHand == 0 ? "hand_L" : "hand_R");
		if (!attachment)
			return false;
		m_grenadeAttachmentWeapon = weapon->GetEntityId();
		m_grenadeAttachmentSide = m_grenadeHand;
	}

	IAttachmentObject* binding = attachment->GetIAttachmentObject();
	if (!binding || binding->GetIStatObj() != model)
	{
		if (binding)
			attachment->ClearBinding();
		auto* geometry = new CCGFAttachment();
		geometry->pObj = model;
		attachment->AddBinding(geometry);
	}
	attachment->SetAttRelativeDefault(QuatT(m_grenadeHandMount));
	attachment->HideAttachment(0);
	return attachment->GetIAttachmentObject() != nullptr;
}

void VRManager::UpdateGrenadeModel(COffHand& offHand, int mode, const Matrix34& transform, bool useMeshPivot)
{
	IEntity* entity = gEnv->pEntitySystem->GetEntity(m_grenadeModel);
	if (mode < 0)
	{
		DetachGrenadeFromHand();
		if (entity)
			entity->Hide(true);
		return;
	}

	if (!entity)
	{
		SEntitySpawnParams params;
		params.pClass = gEnv->pEntitySystem->GetClassRegistry()->GetDefaultClass();
		params.sName = "VR grenade display";
		params.nFlags = ENTITY_FLAG_CLIENT_ONLY | ENTITY_FLAG_NO_SAVE | ENTITY_FLAG_NO_PROXIMITY;
		params.vPosition = transform.GetTranslation();
		entity = gEnv->pEntitySystem->SpawnEntity(params);
		if (!entity)
			return;
		m_grenadeModel = entity->GetId();
		m_grenadeModelMode = -1;
	}

	if (mode != m_grenadeModelMode)
	{
		IStatObj* model = offHand.GetVRGrenadeModel(mode);
		if (!model || model->IsDefaultObject())
		{
			IFireMode* fireMode = offHand.GetFireMode(mode);
			const SAmmoParams* ammo = fireMode ? g_pGame->GetWeaponSystem()->GetAmmoParams(fireMode->GetAmmoType()) : nullptr;
			model = ammo ? ammo->fpGeometry : nullptr;
		}
		if (!model || model->IsDefaultObject())
		{
			entity->Hide(true);
			return;
		}

		// LoadGeometry registers the render proxy as well as assigning the item mesh.
		if (entity->LoadGeometry(0, model->GetFilePath()) != 0 || !entity->GetStatObj(0))
		{
			entity->Hide(true);
			return;
		}
		entity->SetSlotFlags(0, (entity->GetSlotFlags(0) | ENTITY_SLOT_RENDER) & ~ENTITY_SLOT_RENDER_NEAREST);
		if (auto* proxy = static_cast<IEntityRenderProxy*>(entity->GetProxy(ENTITY_PROXY_RENDER)))
		{
			if (IRenderNode* node = proxy->GetRenderNode())
			{
				node->SetViewDistRatio(255);
				node->SetLodRatio(255);
				node->SetRndFlags(ERF_RENDER_ALWAYS, true);
				node->SetRndFlags(ERF_REGISTER_BY_POSITION, true);
			}
		}
		m_grenadeModelMode = mode;
		CryLogAlways("VR grenade model loaded: %s", model->GetFilePath());
	}

	if (useMeshPivot && m_grenadeHand >= 0 && AttachGrenadeToHand(entity->GetStatObj(0)))
	{
		entity->Hide(true);
		return;
	}
	DetachGrenadeFromHand();
	Matrix34 modelTransform = transform;
	if (!useMeshPivot)
		modelTransform.AddTranslation(-transform.TransformVector(entity->GetStatObj(0)->GetAABB().GetCenter()));
	entity->SetWorldTM(modelTransform);
	SyncEquipmentCloak(*entity, GetLocalPlayer());
	if (entity->IsHidden())
		entity->Hide(false);
}

void VRManager::DrawGrenadeArc() const
{
	if (m_grenadeArcCount < 2)
		return;

	IRenderAuxGeom* render = gEnv->pRenderer->GetIRenderAuxGeom();
	const SAuxGeomRenderFlags previous = render->GetRenderFlags();
	SAuxGeomRenderFlags flags;
	flags.SetMode2D3DFlag(e_Mode3D);
	flags.SetDepthTestFlag(e_DepthTestOff);
	flags.SetDepthWriteFlag(e_DepthWriteOff);
	flags.SetDrawInFrontMode(e_DrawInFrontOn);
	render->SetRenderFlags(flags);

	const int rgb = g_pGameCVars->hud_colorLine;
	const ColorB hudColor((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
	const ColorB color = m_grenadeAimActive ? hudColor : ColorB(255, 56, 49);
	for (unsigned int i = 1; i < m_grenadeArcCount; ++i)
		render->DrawLine(m_grenadeArc[i - 1], color, m_grenadeArc[i], color, 3.f);
	render->DrawSphere(m_grenadeArc[m_grenadeArcCount - 1], 0.035f, color, false);
	render->Flush();
	render->SetRenderFlags(previous);
}
