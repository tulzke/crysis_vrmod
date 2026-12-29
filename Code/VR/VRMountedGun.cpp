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
	constexpr float MaxLeadDegrees = 5.f;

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

	void PositionGun(IEntity& gun, IVehiclePart& joint, const Matrix34& gunInJoint, const VRMountedAim* aim)
	{
		// MountAtEntity parents the gun directly to the vehicle. Keep the pin's
		// position and apply both hand angles in the actual turret frame.
		Matrix34 pin = joint.GetLocalTM(false);
		if (aim)
		{
			const Vec2 hand = aim->RelativeAim();
			const Matrix33 turret(joint.GetParent()->GetLocalTM(false));
			pin.SetRotation33(turret * Matrix33::CreateRotationZ(hand.x) * Matrix33::CreateRotationX(hand.y));
		}
		const Matrix34 local = pin * gunInJoint;
		if (!gun.GetLocalTM().IsEquivalent(local, 1e-5f))
			gun.SetLocalTM(local);
	}

	void DriveTurret(IVehicle& vehicle, EntityId gunner, const Vec2& target, const Vec2& actual, float dt, bool smoothJeepTurn)
	{
		// RotateTurret owns both world-space joints. Send the remaining error as
		// relative input, bounded like a full stick in CVehicleClient::PreUpdate.
		// Positive vehicle input turns right / down, opposite to mount angles.
		const float yawError = RAD2DEG(SignedAngle(actual.x - target.x));
		const float pitch = RAD2DEG(actual.y - target.y);
		const float maxYaw = 25.f * 30.f * dt;
		const float maxPitch = 12.25f * 30.f * dt;
		// At the allowed lead the motor needs a full frame's worth of input,
		// even on long frames. Keep the existing settling and snap response.
		const float yawInput = smoothJeepTurn ? yawError * (maxYaw / MaxLeadDegrees) : yawError;
		if (fabsf(yawError) > 0.01f)
			vehicle.OnAction(eVAI_RotateYaw, eAAM_OnPress, clamp_tpl(yawInput, -maxYaw, maxYaw), gunner);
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

float VRManager::MountedVehicleTurnSpeed() const
{
	const float speed = g_pGameCVars->vr_controller_yaw_speed;
	// Both LTVs specify yawSpeed=75. At the default smooth-turn setting
	// use the full traverse speed, retaining slower comfort settings.
	return m_mountedGun.jeep ? 75.f * min(1.f, speed / 45.f) : speed;
}

void VRManager::SyncMountedGunPose() const
{
	const auto& mount = m_mountedGun;
	if (!mount.jeep)
		return;

	CPlayer* player = GetLocalPlayer();
	IVehicle* vehicle = player ? player->GetLinkedVehicle() : nullptr;
	if (!vehicle || vehicle->GetEntityId() != mount.jeep)
		return;
	CWeapon* gun = GetMountedGun(player);
	if (!gun || gun->GetEntityId() != mount.weapon)
		return;
	PositionGun(*gun->GetEntity(), *vehicle->GetWeaponParentPart(mount.weapon), mount.gunInJoint, &mount.aim);
}

void VRManager::ResetMountedGun(bool keepView)
{
	if (!m_mountedGun.weapon)
		return;
	if (keepView)
		m_mountedGun.held[0] = m_mountedGun.held[1] = false;
	else
	{
		if (m_mountedGun.jeep)
		{
			IEntity* gun = gEnv->pEntitySystem->GetEntity(m_mountedGun.weapon);
			IVehicle* vehicle = g_pGame->GetIGameFramework()->GetIVehicleSystem()->GetVehicle(m_mountedGun.jeep);
			if (gun && vehicle && gun->GetParent() == vehicle->GetEntity())
			{
				if (IVehiclePart* joint = vehicle->GetWeaponParentPart(m_mountedGun.weapon))
					PositionGun(*gun, *joint, m_mountedGun.gunInJoint, nullptr);
			}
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
			if (!strcmp(vehicleClass, "Asian_ltv") || !strcmp(vehicleClass, "US_ltv"))
			{
				mount.jeep = vehicle->GetEntityId();
				mount.gunInJoint = pitch->GetLocalTM(false).GetInvertedFast() * gun.GetEntity()->GetLocalTM();
				// The handles are only 12 cm behind the pin (46 cm on the tripod).
				// Scale displacement from the grip, keeping the real pivot and stops.
				aim.handSensitivity = 0.6f;
				aim.followRate = 19.f;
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
		const Vec3 lever = mount.gunInJoint.TransformPoint(handles);
		aim.handles = Vec3(0.f, lever.y, lever.z);
		// A neutral pair of hands is 40 cm forward and 20 cm below eye level.
		// Never attach the eyes to the firing animation's camera_helper.
		mount.eyeOffset = lever + Vec3(0.f, -0.40f, 0.20f);
		if (pitch)
			mount.eyeOffset += pitch->GetLocalBaseTM().GetTranslation();
		SAFE_HUD_FUNC(UpdateCrosshairVisibility());
	}

	const bool smoothVehicleTurn = vehicle && turn != 0.f && !g_pGameCVars->vr_turn_mode;
	if (smoothVehicleTurn)
	{
		// A smooth stick can outrun the motor. Limit new input in that direction
		// without pulling the headset back or cutting a snap turn short.
		const float lead = DEG2RAD(MaxLeadDegrees);
		const float lag = SignedAngle((mount.jeep ? aim.bodyYaw : aim.angle.x) - actual.x);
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
		// Only the stick drives the jeep motor. Follow already supplies all
		// hand inertia, including elevation, just as on the stationary gun.
		const Vec2 target = mount.jeep ? Vec2(aim.bodyYaw, actual.y) : aim.angle;
		if (mount.jeep)
			PositionGun(*gun.GetEntity(), *pitch, mount.gunInJoint, &aim);
		if (dt > 0.f)
			DriveTurret(*vehicle, player.GetEntityId(), target, actual, dt, mount.jeep && smoothVehicleTurn);
	}
}
