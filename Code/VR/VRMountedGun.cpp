#include "StdAfx.h"
#include "VRManager.h"

#include "Game.h"
#include "GameCVars.h"
#include "IVehicleSystem.h"
#include "OpenXRRuntime.h"
#include "Player.h"
#include "VRRenderer.h"
#include "Weapon.h"

namespace
{
	const char* const Handles[] = { "grip_left", "grip_right" };

	float Yaw(const Vec3& forward)
	{
		return cry_atan2f(-forward.x, forward.y);
	}

	float Pitch(const Vec3& forward)
	{
		return cry_asinf(clamp_tpl(forward.z, -1.f, 1.f));
	}

	float SignedAngle(float angle)
	{
		return cry_atan2f(sinf(angle), cosf(angle));
	}

	Vec2 TurretAngles(IVehiclePart& yaw, IVehiclePart& pitch)
	{
		return Vec2(Yaw(yaw.GetLocalTM(true).GetColumn1()), Pitch(pitch.GetLocalTM(true).GetColumn1()));
	}

	Matrix34 SwivelGun(const Matrix34& neutral, const Vec3& pivot, float pitch, float yaw)
	{
		// The gun entity already inherits pitch. Swivel about the upright pin
		// in the turret frame, keeping the weapon joint at its original position.
		const Matrix33 elevation = Matrix33::CreateRotationX(pitch);
		const Matrix33 swivel = elevation.GetTransposed() * Matrix33::CreateRotationZ(yaw) * elevation;
		Matrix34 slot = neutral;
		slot.SetRotation33(swivel * Matrix33(neutral));
		slot.SetTranslation(pivot + swivel * (neutral.GetTranslation() - pivot));
		return slot;
	}

	void DriveTurret(IVehicle& vehicle, EntityId gunner, const Vec2& target, const Vec2& actual, float dt)
	{
		// RotateTurret owns both world-space joints. Send the remaining error as
		// relative input, bounded like a full stick in CVehicleClient::PreUpdate.
		// Positive vehicle input turns right / down, opposite to mount angles.
		const float yaw = RAD2DEG(SignedAngle(actual.x - target.x));
		const float pitch = RAD2DEG(actual.y - target.y);
		const float maxYaw = 25.f * 30.f * dt;
		const float maxPitch = 12.25f * 30.f * dt;
		if (fabsf(yaw) > 0.01f)
			vehicle.OnAction(eVAI_RotateYaw, eAAM_OnPress, clamp_tpl(yaw, -maxYaw, maxYaw), gunner);
		if (fabsf(pitch) > 0.01f)
			vehicle.OnAction(eVAI_RotatePitch, eAAM_OnPress, clamp_tpl(pitch, -maxPitch, maxPitch), gunner);
	}
}

CWeapon* VRManager::GetMountedGun(CPlayer* player, EntityId selecting) const
{
	// Select runs before LinkToMountedWeapon and before the seat publishes its current weapon.
	if (!player || (!selecting && !player->GetActorStats()->mountedWeaponID && !player->GetLinkedVehicle())
		|| gEnv->bMultiplayer || player->GetHealth() <= 0 || player->IsThirdPerson()
		|| player->GetSpectatorMode() || !gVRRenderer->ShouldRenderVR()
		|| g_pGame->GetIGameFramework()->GetIViewSystem()->IsPlayingCutScene())
		return nullptr;

	EntityId id = selecting ? selecting : player->GetActorStats()->mountedWeaponID;
	IVehicle* vehicle = player->GetLinkedVehicle();
	if (vehicle)
	{
		IVehicleSeat* seat = vehicle->GetSeatForPassenger(player->GetEntityId());
		if (!seat || seat->IsDriver() || !seat->IsGunner())
			return nullptr;
		if (!selecting)
			id = vehicle->GetCurrentWeaponId(player->GetEntityId());
		if (!id || vehicle->GetWeaponParentSeat(id) != seat)
			return nullptr;
		IVehiclePart* pitch = vehicle->GetWeaponParentPart(id);
		if (!pitch || !pitch->GetParent() || pitch->GetName() != "shiten" || pitch->GetParent()->GetName() != "shitenTurret")
			return nullptr;
	}
	CWeapon* gun = id ? player->GetWeapon(id) : nullptr;
	if (!gun || !gun->IsMounted() || gun->GetOwnerId() != player->GetEntityId())
		return nullptr;
	const char* name = gun->GetEntity()->GetClass()->GetName();
	if (vehicle)
		return (!strcmp(name, "VehicleShiTenV2") || !strcmp(name, "VehicleUSMachinegun")) ? gun : nullptr;
	return !strcmp(name, "ShiTen") ? gun : nullptr;
}

void VRManager::ResetMountedGun(bool keepView)
{
	if (!m_mountedGun.weapon)
		return;
	if (keepView)
		m_mountedGun.held[0] = m_mountedGun.held[1] = false;
	else
	{
		if (m_mountedGun.independentYaw)
		{
			IEntity* gun = gEnv->pEntitySystem->GetEntity(m_mountedGun.weapon);
			if (gun && gun->IsSlotValid(CItem::eIGS_FirstPerson))
				gun->SetSlotLocalTM(CItem::eIGS_FirstPerson, m_mountedGun.neutralSlot);
		}
		m_mountedGun = MountedGun{};
		SAFE_HUD_FUNC(UpdateCrosshairVisibility());
	}
}

Ang3 VRManager::MountedGunRotation(CPlayer& player) const
{
	// Feed the regular actor rotation and view limits. UpdateMounted, the HUD
	// and the fire mode then all read the same in-game aim.
	const Vec3 forward = player.GetViewQuat().GetColumn1();
	const Vec2& angle = m_mountedGun.aim.angle;
	return Ang3(angle.y - Pitch(forward), 0.f, SignedAngle(m_mountedGun.mountYaw + angle.x - Yaw(forward)));
}

void VRManager::UpdateMountedGun(CPlayer& player, CWeapon& gun, const bool (&down)[2],
	const bool (&pressed)[2], bool stabilize, float turn)
{
	auto& mount = m_mountedGun;
	auto& aim = mount.aim;
	IVehicle* vehicle = player.GetLinkedVehicle();
	IVehiclePart* pitch = vehicle ? vehicle->GetWeaponParentPart(gun.GetEntityId()) : nullptr;
	IVehiclePart* yaw = pitch ? pitch->GetParent() : nullptr;
	if (vehicle && !yaw)
		return;
	const Vec2 actual = yaw ? TurretAngles(*yaw, *pitch) : Vec2(ZERO);
	const float dt = min(0.1f, gEnv->pTimer->GetFrameTime());
	const bool entering = !mount.weapon;
	if (entering)
	{
		// The first-person model may not have been loaded on the first seat frame.
		ICharacterInstance* model = gun.GetEntity()->GetCharacter(CItem::eIGS_FirstPerson);
		if (!model || !model->GetISkeletonPose())
			return;
		for (const char* handle : Handles)
			if (model->GetISkeletonPose()->GetJointIDByName(handle) < 0)
				return;

		mount.weapon = gun.GetEntityId();
		if (vehicle)
		{
			aim.angle = actual;
			yaw->GetRotationLimits(2, aim.minYaw, aim.maxYaw);
			pitch->GetRotationLimits(0, aim.minPitch, aim.maxPitch);
			const char* vehicleClass = vehicle->GetEntity()->GetClass()->GetName();
			mount.independentYaw = !strcmp(vehicleClass, "Asian_ltv") || !strcmp(vehicleClass, "US_ltv");
			if (mount.independentYaw)
			{
				mount.neutralSlot = gun.GetEntity()->GetSlotLocalTM(CItem::eIGS_FirstPerson, false);
				mount.pivot = gun.GetSlotHelperPos(CItem::eIGS_FirstPerson, "weapon", false);
			}
		}
		else
		{
			const Vec3 limits = gun.GetMountedAngleLimits();
			if (limits.z > 0.f && limits.z < 180.f)
			{
				aim.maxYaw = DEG2RAD(limits.z);
				aim.minYaw = -aim.maxYaw;
			}
			aim.minPitch = DEG2RAD(limits.x);
			aim.maxPitch = DEG2RAD(limits.y);
			mount.mountYaw = Yaw(gun.GetMountedDir());
			const Vec3 dir = gun.GetEntity()->GetWorldTM().GetColumn1();
			aim.angle = Vec2(SignedAngle(Yaw(dir) - mount.mountYaw), Pitch(dir));
		}
		aim.bodyYaw = aim.angle.x;
		const Vec3 handles = (gun.GetSlotHelperPos(CItem::eIGS_FirstPerson, Handles[0], false)
			+ gun.GetSlotHelperPos(CItem::eIGS_FirstPerson, Handles[1], false)) * 0.5f;
		aim.handles = Vec3(0.f, handles.y - mount.pivot.y, handles.z - mount.pivot.z);
		// A neutral pair of hands is 40 cm forward and 20 cm below eye level.
		// Never attach the eyes to the firing animation's camera_helper.
		mount.eyeOffset = handles + Vec3(0.f, -0.40f, 0.20f);
		if (pitch)
			mount.eyeOffset += pitch->GetLocalBaseTM().GetTranslation();
		SAFE_HUD_FUNC(UpdateCrosshairVisibility());
	}

	if (vehicle && turn != 0.f && !g_pGameCVars->vr_turn_mode)
	{
		// A smooth stick can outrun the motor. Limit new input in that direction
		// without pulling the headset back or cutting a snap turn short.
		const float lead = DEG2RAD(5.f);
		const float lag = SignedAngle((mount.independentYaw ? aim.bodyYaw : aim.angle.x) - actual.x);
		turn = clamp_tpl(turn, min(0.f, -lead - lag), max(0.f, lead - lag));
	}
	aim.Turn(turn);
	Vec3 origin = gun.GetEntity()->GetWorldPos();
	Matrix33 body = Matrix33::CreateRotationZ(mount.mountYaw + aim.bodyYaw);
	if (yaw)
	{
		origin = yaw->GetWorldTM().GetTranslation();
		body = Matrix33(yaw->GetWorldTM()) * Matrix33(yaw->GetLocalTM(true)).GetTransposed() * body;
	}
	mount.view.SetRotationXYZ(Ang3(0, 0, Yaw(body.GetColumn1())), origin + body * mount.eyeOffset);

	// Handle proximity is tested in the world. Once latched, measure motion in
	// tracking space so the turning gun, vehicle and HMD cannot feed back into it.
	Vec3 center(ZERO);
	int count = 0;
	bool changed = false;
	for (int side = 0; side < 2; ++side)
	{
		const bool wasHeld = mount.held[side];
		const bool tracked = gXR->ArePosesValid() && gXR->GetInput()->HasControllerPose(side);
		mount.held[side] = tracked && down[side] && wasHeld;
		if (tracked && down[side] && !wasHeld && !entering && pressed[side])
		{
			const Vec3 hand = GetWorldControllerTransform(side).GetTranslation();
			const Vec3 handle = gun.GetSlotHelperPos(CItem::eIGS_FirstPerson, Handles[side], true);
			const Vec3 other = gun.GetSlotHelperPos(CItem::eIGS_FirstPerson, Handles[1 - side], true);
			mount.held[side] = VRMountedAim::CanGrab(hand, handle, other);
		}
		changed |= wasHeld != mount.held[side];
		if (mount.held[side])
		{
			center += GetControllerTransform(side).GetTranslation();
			++count;
		}
	}
	if (count)
		center /= float(count);
	if (changed)
	{
		aim.Regrip(center);
		ResetWeaponStabilization();
	}
	if (count)
	{
		Vec2 target = aim.HandTarget(center);
		if (count == 2 && (stabilize || m_stabilizedGrip.valid))
		{
			const Quat rotation = Quat::CreateRotationZ(target.x) * Quat::CreateRotationX(target.y);
			StabilizeGrip(QuatT(rotation, center), GetHandSide(OFF_HAND), stabilize);
			if (m_stabilizedGrip.valid)
			{
				const Vec3 forward = m_stabilizedGrip.rotation.GetColumn1();
				target = Vec2(Yaw(forward), Pitch(forward));
			}
		}
		aim.Follow(target, dt);
	}

	if (vehicle)
	{
		Vec2 target = aim.angle;
		if (mount.independentYaw)
		{
			target.x = aim.bodyYaw;
			gun.GetEntity()->SetSlotLocalTM(CItem::eIGS_FirstPerson,
				SwivelGun(mount.neutralSlot, mount.pivot, actual.y, aim.RelativeAim().x));
		}
		if (dt > 0.f)
			DriveTurret(*vehicle, player.GetEntityId(), target, actual, dt);
	}
}
