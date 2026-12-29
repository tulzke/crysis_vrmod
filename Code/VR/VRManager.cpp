#include "StdAfx.h"
#include "VRManager.h"

#include "Cry_Camera.h"
#include "Fists.h"
#include "GameActions.h"
#include "GameCVars.h"
#include "GameUtils.h"
#include "HandPoses.h"
#include "Hooks.h"
#include "IPlayerInput.h"
#include "OffHand.h"
#include "OpenXRRuntime.h"
#include "VRHaptics.h"
#include "VRRenderer.h"
#include "VRRenderUtils.h"
#include "Weapon.h"
#include "Menus/FlashMenuObject.h"

VRManager s_VRManager;
VRManager* gVR = &s_VRManager;

#ifndef _WIN64
int FASTCALL AI_SmartObjectEvent_Hook(IAISystem* self, void* notUsed, const char* event, IEntity*& user, IEntity*& object, const Vec3* pExtraPoint, bool bHighPriority)
#else
int AI_SmartObjectEvent_Hook(IAISystem* self, const char* event, IEntity*& user, IEntity*& object, const Vec3* pExtraPoint, bool bHighPriority)
#endif
{
	CPlayer* player = gVR->GetLocalPlayer();
	if (player && (player->GetEntity() == user || player->GetEntity() == object))
	{
		if (strcmp("OnUsed", event) == 0 || strcmp("OnUsedRelease", event) == 0)
		{
			player->SignalUsedEntity();
		}
	}
#ifndef _WIN64
	return hooks::CallOriginal(AI_SmartObjectEvent_Hook)(self, notUsed, event, user, object, pExtraPoint, bHighPriority);
#else
	return hooks::CallOriginal(AI_SmartObjectEvent_Hook)(self, event, user, object, pExtraPoint, bHighPriority);
#endif
}

#ifndef _WIN64
void FASTCALL I3DEngine_SetPostEffectParam_Hook(I3DEngine* self, void* notUsed, const char *pParam, float fValue)
#else
void I3DEngine_SetPostEffectParam_Hook(I3DEngine* self, const char *pParam, float fValue)
#endif
{
	if (strcmp("AlienInterference_Amount", pParam) == 0)
	{
		gHaptics->TriggerBHapticsEffect("shake_vest", 0.5f * fValue);
	}
#ifndef _WIN64
	hooks::CallOriginal(I3DEngine_SetPostEffectParam_Hook)(self, notUsed, pParam, fValue);
#else
	hooks::CallOriginal(I3DEngine_SetPostEffectParam_Hook)(self, pParam, fValue);
#endif
}

VRManager::~VRManager()
{
	// if Shutdown isn't properly called, we will get an infinite hang when trying to dispose of our D3D resources after
	// the game already shut down. So just let go here to avoid that
	for (int eye = 0; eye < 2; ++eye)
	{
		m_eyeViews[eye].Detach();
		m_eyeTextures[eye].Detach();
		m_eyeTextures11[eye].Detach();
	}
	m_hudTexture.Detach();
	m_hudTexture11.Detach();
	m_swapchain.Detach();
	m_device.Detach();
	m_context11.Detach();
	m_device11.Detach();
}

bool VRManager::Init()
{
	if (m_initialized)
		return true;

	hooks::InstallVirtualFunctionHook("SmartObjectEvent", gEnv->pAISystem, &IAISystem::SmartObjectEvent, &AI_SmartObjectEvent_Hook);
	hooks::InstallVirtualFunctionHook("SetPostEffectParamFloat", gEnv->p3DEngine, &I3DEngine::SetPostEffectParam, &I3DEngine_SetPostEffectParam_Hook);

	m_viewDistanceRatios[0].cvar = gEnv->pConsole->GetCVar("e_view_dist_ratio");
	m_viewDistanceRatios[1].cvar = gEnv->pConsole->GetCVar("e_view_dist_ratio_detail");
	m_viewDistanceRatios[2].cvar = gEnv->pConsole->GetCVar("e_view_dist_ratio_vegetation");

	m_initialized = true;
	return true;
}

void VRManager::Shutdown()
{
	CryLogAlways("Shutting down VRManager...");
	for (auto& ratio : m_viewDistanceRatios)
	{
		if (ratio.cvar && ratio.applied != ratio.base && ratio.cvar->GetFVal() == ratio.applied)
			ratio.cvar->Set(ratio.base);
		ratio = ViewDistanceRatio{};
	}
	m_viewDistanceFov = 0.f;
	m_viewDistancePercent = 0;

	m_grenadeGripCharacter = nullptr;
	for (EntityId id : {m_reloadMagazineModel, m_reloadPouchModel})
		if (id && gEnv && gEnv->pEntitySystem)
			gEnv->pEntitySystem->RemoveEntity(id);
	m_reloadMagazineModel = m_reloadPouchModel = 0;
	for (auto& rig : m_reloadRigs)
		rig = ReloadRig{};
	m_shotgunRig = ShotgunRig{};
	m_pistolRig = PistolRig{};
	m_rifleDrop = MagazineDrop{};
	m_shotgunGrip = ShotgunGrip{};
	m_manualReload = ReloadInteraction{};
	m_weaponMenu = WeaponMenu{};
	m_rightPistolSupportCharacter = nullptr;
	m_rightPistolSupportReady = false;

	gVRRenderUtils->Shutdown();

	for (int eye = 0; eye < 2; ++eye)
	{
		m_eyeViews[eye].Reset();
		m_eyeTextures[eye].Reset();
		m_eyeTextures11[eye].Reset();
	}
	m_hudTexture.Reset();
	m_hudTexture11.Reset();
	m_swapchain.Reset();
	m_device.Reset();
	m_context11.Reset();
	m_device11.Reset();

	m_initialized = false;
}

void VRManager::ReinitializeXR()
{
	gXR->GetInput()->ResetWeaponInput();
	gXR->Shutdown();
	gXR->Init();
	LUID requiredAdapterLuid;
	D3D_FEATURE_LEVEL requiredLevel;
	// need to call this, otherwise creating session results in error
	gXR->GetD3D11Requirements(&requiredAdapterLuid, &requiredLevel);
	gXR->CreateSession(m_device11.Get());
}

namespace
{
	// Use different start and stop thresholds so noise near the boundary
	// cannot repeatedly release and re-engage the hold.
	float AimFollowBlend(float error, float radius, float dt, float slowRate, float fastRate, float& follow)
	{
		if (error <= radius * (follow > 0.f ? 0.45f : 1.f))
		{
			follow = 0.f;
			return 0.f;
		}

		// Reach the fast response at four radii. Let it decay briefly after a
		// turn so the last fraction of the movement doesn't trail behind.
		const float relativeError = error / radius;
		const float t = clamp_tpl((relativeError - 1.f) / 3.f, 0.f, 1.f);
		const float movement = t * t * (3.f - 2.f * t);
		follow = max(0.01f, max(movement, follow * expf(-dt / 0.06f)));
		// Slow fine adjustments near the stop threshold to avoid stepping
		// between moving and holding during a very slow pan.
		const float fine = clamp_tpl((relativeError - 0.4f) / 0.6f, 0.f, 1.f);
		return fine * (1.f - expf(-dt * (slowRate + (fastRate - slowRate) * follow)));
	}
}

void VRManager::AimPose::Update(const Quat& target, const Vec3& center, float dt, float slowRate,
	float fastRotationRate, float fastPositionRate, float holdDegrees, float holdMeters)
{
	if (!valid || dt > 0.25f)
	{
		rotation = target;
		position = center;
		rotationFollow = positionFollow = 0.f;
	}
	else if (holdDegrees <= 0.f)
	{
		rotation = Quat::CreateSlerp(rotation, target, 1.f - expf(-dt * slowRate));
		position = center;
		rotationFollow = positionFollow = 0.f;
	}
	else if (dt > 0.f)
	{
		const Quat delta = target * rotation.GetInverted();
		// atan2 retains sub-degree precision when the quaternion dot rounds to 1.
		const float angle = 2.f * atan2f(delta.v.GetLength(), fabsf(delta.w));
		const float rotationBlend = AimFollowBlend(angle, DEG2RAD(holdDegrees), dt, slowRate, fastRotationRate, rotationFollow);
		const float positionBlend = AimFollowBlend(center.GetDistance(position), holdMeters, dt, slowRate, fastPositionRate, positionFollow);
		if (rotationBlend > 0.f)
			rotation = Quat::CreateSlerp(rotation, target, rotationBlend);
		position = Vec3::CreateLerp(position, center, positionBlend);
	}
	valid = true;
}

void VRManager::UpdateBinocularPose(const Quat& head, const Vec3& center, float zoomScale, float hold)
{
	const float baseMs = g_pGameCVars->vr_binocular_smoothing_ms;
	if (baseMs <= 0.f)
		m_binocularView.valid = false;
	const float slowRate = 1000.f * zoomScale / max(0.01f, baseMs);
	const float fastRate = max(1000.f / 12.f, 3000.f / max(0.01f, baseMs));
	const float radius = hold * min(1.f, 0.125f / zoomScale);
	// At the default 8x hold radius, ignore translations up to 1.5 mm.
	m_binocularView.Update(head, center, gEnv->pTimer->GetRealFrameTime(), slowRate, fastRate, fastRate,
		radius, 0.0015f * (radius / 0.08f));
}

Matrix34 VRManager::GetBinocularCenterTransform() const
{
	const Matrix33 reference = GetReferenceTransform();
	return Matrix34::Create(Vec3(1.f, 1.f, 1.f), Quat(reference) * m_binocularView.rotation,
		reference * (m_binocularView.position - m_referencePosition));
}

void VRManager::AwaitFrame()
{
	if (!m_initialized)
		return;

	gXR->AwaitFrame();
	// Vehicle updates can reattach the weapon after input. Refresh once for both eyes.
	SyncMountedGunPose();
	UpdateFirstPersonDepth();
	const bool active = gVRRenderer->AreBinocularsActive() && gXR->ArePosesValid();
	if (active && gVRRenderer->GetRenderMode() == RM_BINOCULARS)
		UpdateBinocularProjection();
	else
	{
		// Cinematic binoculars keep their original constant-rate rotation filter.
		if (active && g_pGame->GetIGameFramework()->GetIViewSystem()->IsPlayingCutScene())
		{
			const Matrix34 left = gXR->GetRenderEyeTransform(0);
			const Matrix34 right = gXR->GetRenderEyeTransform(1);
			UpdateBinocularPose(Quat::CreateSlerp(Quat(left), Quat(right), 0.5f),
				0.5f * (left.GetTranslation() + right.GetTranslation()), GetBinocularZoomScale(), 0.f);
		}
		else
			m_binocularView.valid = false;
		m_binocularInverseDepth = 0.f;
	}
	m_prevViewYaw = m_updatedViewYaw;
}

ID3D10Texture2D* VRManager::CaptureEye(int eye)
{
	if (!m_swapchain)
		return nullptr;

	if (!m_device)
		InitDevice(m_swapchain.Get());

	if (!m_eyeTextures[eye])
	{
		CreateEyeTexture(eye);
		if (!m_eyeTextures[eye])
			return nullptr;
	}

	D3D10_TEXTURE2D_DESC desc;
	m_eyeTextures[eye]->GetDesc(&desc);
	Vec2i expectedSize = GetRenderSize();
	if (desc.Width != expectedSize.x || desc.Height != expectedSize.y)
	{
		// recreate with new resolution
		CreateEyeTexture(eye);
		if (!m_eyeTextures[eye])
			return nullptr;
	}

	// acquire and copy the current swap chain buffer to the eye texture
	auto* texture = m_eyeTextures[eye].Get();
	return CopyBackbufferToTexture(texture) ? texture : nullptr;
}

void VRManager::CaptureHUD()
{
	if (!m_swapchain)
		return;

	if (!m_device)
		InitDevice(m_swapchain.Get());

	if (!m_hudTexture)
	{
		CreateHUDTexture();
		if (!m_hudTexture)
			return;
	}

	D3D10_TEXTURE2D_DESC desc;
	m_hudTexture->GetDesc(&desc);
	Vec2i expectedSize = GetRenderSize();
	if (desc.Width != expectedSize.x || desc.Height != expectedSize.y)
	{
		// recreate with new resolution
		CreateHUDTexture();
		if (!m_hudTexture)
			return;
	}

	// acquire and copy the current swap chain buffer to the HUD texture
	CopyBackbufferToTexture(m_hudTexture.Get());

	// mirror the current eye texture to the backbuffer
	int mirrorEye = g_pGameCVars->vr_mirror_eye == 1 ? 1 : 0;
	const VRRenderMode mode = gVRRenderer->GetRenderMode();
	RectF bounds;
	if (mode == RM_VR && g_pGameCVars->vr_enable_frustum_tweaks)
		bounds = GetEffectiveRenderLimits(mirrorEye);
	if (mode != RM_2D)
		gVRRenderUtils->CopyEyeToScreenMirror(m_eyeViews[mirrorEye].Get(), bounds);
}

void VRManager::SetSwapChain(IDXGISwapChain *swapchain)
{
	if (swapchain != m_swapchain.Get())
	{
		m_device.Reset();
	}

	m_swapchain = swapchain;
	if (!m_device)
	  InitDevice(swapchain);
}

void VRManager::FinishFrame(bool didRenderThisFrame)
{
	if (!m_initialized || !m_device || !m_device11 || !m_hudTexture11)
		return;

	if (!didRenderThisFrame)
	{
		// bit late technically, but need to do this to be able to update the HUD
		gXR->AwaitFrame();
	}

	ReleaseTextureSync(m_hudTexture.Get(), 1);

	AcquireTextureSync(m_hudTexture11.Get(), 1);
	gXR->SubmitHud(m_hudTexture11.Get());
	ReleaseTextureSync(m_hudTexture11.Get(), 0);

	if (!didRenderThisFrame)
	{
		gXR->FinishFrame();
		return;
	}

	ReleaseTextureSync(m_eyeTextures[0].Get(), 1);
	ReleaseTextureSync(m_eyeTextures[1].Get(), 1);
	AcquireTextureSync(m_eyeTextures11[0].Get(), 1);
	AcquireTextureSync(m_eyeTextures11[1].Get(), 1);
	// Binoculars submit the full image with their own off-axis projection.
	const bool crop = gVRRenderer->GetRenderMode() == RM_VR;
	RectF leftBounds = crop ? GetEffectiveRenderLimits(0) : RectF();
	RectF rightBounds = crop ? GetEffectiveRenderLimits(1) : RectF();
	gXR->SubmitEyes(m_eyeTextures11[0].Get(), leftBounds, m_eyeTextures11[1].Get(), rightBounds);
	ReleaseTextureSync(m_eyeTextures11[0].Get(), 0);
	ReleaseTextureSync(m_eyeTextures11[1].Get(), 0);

	gXR->FinishFrame();

	UpdateSmoothedPlayerHeight();
}

Vec2i VRManager::GetRenderSize() const
{
	float ll, lr, lt, lb, rl, rr, rt, rb;
	gXR->GetFov(0, ll, lr, lt, lb);
	gXR->GetFov(1, rl, rr, rt, rb);
	if (ll == 0)
	{
		// XR is not running, yet
		return Vec2i(gEnv->pRenderer->GetWidth(), gEnv->pRenderer->GetHeight());
	}
	float verticalFov = max(max(fabsf(lt), fabsf(lb)), max(fabsf(rt), fabsf(rb)));
	float horizontalFov = max(max(fabsf(ll), fabsf(lr)), max(fabsf(rl), fabsf(rr)));
	float vertRenderScale = 2.f * verticalFov / min(fabsf(lt) + fabsf(lb), fabsf(rt) + fabsf(rb));

	Vec2i renderSize = gXR->GetRecommendedRenderSize();
	renderSize.y *= vertRenderScale;
	renderSize.x = renderSize.y * horizontalFov / verticalFov;
	return renderSize;
}

Vec3 VRManager::EstimateShoulderPosition(int side, const Vec3& handPos, float minDistance, float maxDistance)
{
	CPlayer *player = static_cast<CPlayer *>(gEnv->pGame->GetIGameFramework()->GetClientActor());
	if (!player)
		return Vec3(0, 0, 0);

	CCamera view = gVRRenderer->GetCurrentViewCamera();
	ModifyViewCamera(side, view);

	Vec3 estimatedShoulderPos = view.GetMatrix() * Vec3((-1.f + 2.f * side) * 0.2f, +0.05f, -0.3f);
	float distance = handPos.GetDistance(estimatedShoulderPos);
	Vec3 handToShoulderDir = (estimatedShoulderPos - handPos).GetNormalized();

	if (distance < minDistance)
	{
		// we'll need to adjust the shoulder position, but be careful that we don't accidentally put the shoulder
		// in the player's face if the hand is behind the head
		// move shoulder back from head
		Vec3 fwd = view.GetMatrix().GetColumn1();
		float angle = cry_acosf(fwd.Dot(handToShoulderDir));
		float moveAmount = cry_cosf(angle) * distance + cry_sqrtf_fast(minDistance * minDistance - distance * distance * cry_sinf(angle) * cry_sinf(angle));
		estimatedShoulderPos -= moveAmount * fwd;

		distance = handPos.GetDistance(estimatedShoulderPos);
	}

	if (distance > maxDistance)
	{
		estimatedShoulderPos = handPos + handToShoulderDir * maxDistance;
	}

	return estimatedShoulderPos;
}

void VRManager::ModifyViewCamera(int eye, CCamera& cam)
{
	if (IsEquivalent(cam.GetPosition(), Vec3(0, 0, 0), VEC_EPSILON))
	{
		// no valid camera set, leave it
		return;
	}

	if (!m_initialized)
	{
		if (eye == 1)
		{
			Vec3 pos = cam.GetPosition();
			pos.x += 0.1f;
			cam.SetPosition(pos);
		}
		return;
	}

	Matrix34 viewMat = GetBaseVRTransform(true);

	Matrix34 eyeMat = gVRRenderer->AreBinocularsActive() ? GetBinocularEyeTransform(eye) : GetEyeTransform(eye);
	Vec3 eyePos = eyeMat.GetTranslation();
	eyeMat.SetTranslation(eyePos);
	viewMat = viewMat * eyeMat;

	cam.SetMatrix(viewMat);

	if (gVRRenderer->AreBinocularsActive() && gVRRenderer->GetRenderMode() == RM_BINOCULARS)
	{
		const Vec2i size = GetRenderSize();
		cam.SetFrustum(size.x, size.y, m_binocularProjection.verticalFov, cam.GetNearPlane(), cam.GetFarPlane());
		return;
	}

	// we don't have obvious access to the projection matrix, and the camera code is written with symmetric projection in mind
	// for now, set up a symmetric FOV and cut off parts of the image during submission
	float tanl, tanr, tant, tanb;
	gXR->GetFov(eye, tanl, tanr, tant, tanb);
	float verticalFov = max(fabsf(tant), fabsf(tanb));
	if (gVRRenderer->AreBinocularsActive())
	{
		float zoomScale = GetBinocularZoomScale();
		verticalFov *= zoomScale;
		tanl *= zoomScale;
		tanr *= zoomScale;
		tant *= zoomScale;
		tanb *= zoomScale;
	}
	float vertFov = atanf(verticalFov) * 2;
	Vec2i renderSize = GetRenderSize();
	// DRAW_NEAREST_MIN is for the short weapon pass. Using it for the world loses depth precision on distant terrain.
	cam.SetFrustum(renderSize.x, renderSize.y, vertFov, cam.GetNearPlane(), cam.GetFarPlane());

	if (g_pGameCVars->vr_enable_frustum_tweaks)
	{
		// but we can set up frustum planes for our asymmetric projection, which should help culling accuracy.
		cam.UpdateFrustumFromVRRaw(tanl, tanr, tanb, tant);
	}
}

void VRManager::ModifyViewCameraFor3DCinema(int eye, CCamera& cam)
{
	Matrix34 transform = cam.GetMatrix();
	Vec3 pos = transform.GetTranslation();
	pos += g_pGameCVars->vr_cinema_3d_eye_dist * transform.GetColumn0().GetNormalized() * (eye == 0 ? -1 : 1);
	transform.SetTranslation(pos);
	cam.SetMatrix(transform);
}

void VRManager::ModifyViewForBinoculars(SViewParams& view)
{
	Matrix34 head = GetBaseVRTransform(true) * GetBinocularEyeTransform(0);
	Matrix34 rightEye = GetBaseVRTransform(true) * GetBinocularEyeTransform(1);
	view.rotation = Quat::CreateSlerp(Quat(head), Quat(rightEye), 0.5f);
	view.position = (head.GetTranslation() + rightEye.GetTranslation()) * 0.5f;
	if (gVRRenderer->GetRenderMode() == RM_BINOCULARS)
		view.fov = m_binocularProjection.verticalFov;
}

void VRManager::ModifyCameraFor2D(CCamera& cam)
{
	if (gVRRenderer->AreBinocularsActive())
		return;

	CPlayer* player = GetLocalPlayer();
	CWeapon* weapon = player ? player->GetWeapon(player->GetCurrentItemId()) : nullptr;
	if (!weapon || !(weapon->IsZoomed() || weapon->IsZooming()) || player->GetLinkedVehicle())
		return;

	Vec3 scopePos;
	const SPlayerStats &stats = *static_cast<const SPlayerStats*>(player->GetActorStats());
	Ang3 angles = stats.FPWeaponAngles;
	angles.y = 0;
	Matrix34 weaponView = Matrix34::CreateRotationXYZ(angles);
	if (!weapon->GetScopePosition(scopePos))
	{
		scopePos = stats.FPWeaponPos;
	}
	else
	{
		scopePos -= 0.1f * weaponView.GetColumn1();
	}
	weaponView.SetTranslation(scopePos);
	cam.SetMatrix(weaponView);
}

inline float GetAngleDifference360( float a1, float a2 )
{
	float res = a1-a2;
	if (res > gf_PI)
		res = res - gf_PI2;
	else if (res < -gf_PI)
		res = gf_PI2 + res;
	return res;
}

void VRManager::ModifyWeaponPosition(CPlayer* player, Ang3& weaponAngles, Vec3& weaponPosition, bool slave)
{
	if (g_pGame->GetMenu()->IsMenuActive())
		return;

	CWeapon* weapon = player->GetWeapon(player->GetCurrentItemId());
	if (!weapon || (weapon->IsModifying() && !IsWeaponMenuOwner(weapon->GetEntityId()))
		|| (!gVRRenderer->ShouldRenderVR() && !weapon->IsZoomed() && !weapon->IsZooming()))
		return;

	if (slave)
	{
		if (!weapon->GetDualWieldSlave())
			return;
		weapon = static_cast<CWeapon*>(weapon->GetDualWieldSlave()->GetIWeapon());
	}

	int weaponHand = g_pGameCVars->vr_weapon_hand;
	if (weapon->IsDualWieldMaster())
		weaponHand = 1;
	if (weapon->IsDualWieldSlave())
		weaponHand = 0;
	if (UsesIndependentPistolGrip(*weapon))
	{
		weaponHand = GetPistolHand(weapon->GetEntityId());
		if (weaponHand < 0)
		{
			// The engine still reads the primary pose when only the paired pistol is drawn.
			CWeapon* held = slave ? nullptr : GetHeldPistol(0);
			if (!held && !slave)
				held = GetHeldPistol(1);
			if (!held)
				return;
			weapon = held;
			weaponHand = GetPistolHand(held->GetEntityId());
		}
	}

	if (IsWeaponHeldOnlyByOffHand(weapon->GetEntityId()))
	{
		Matrix34 trackedTransform = GetOffHandWeaponTransform(*weapon, true);
		weaponPosition = trackedTransform.GetTranslation();
		weaponAngles = Ang3(trackedTransform);
		return;
	}

	const Matrix34 adjustedControllerTransform = GetBaseVRTransform(true) * GetWeaponGripInPlayer(*weapon, weaponHand);
	Matrix34 inverseWeaponGripTransform = weapon->GetInverseGripTransform();
	Matrix34 trackedTransform = adjustedControllerTransform * inverseWeaponGripTransform;
	weaponPosition = trackedTransform.GetTranslation();
	weaponAngles = Ang3(trackedTransform);

	if (weapon->IsZoomed())
	{
		weaponAngles.y = 0;
		// smooth weapon orientation with exponential decay, since otherwise zoom is extremely unstable
		IZoomMode* zm = weapon->GetZoomMode(weapon->GetCurrentZoomMode());
		float factor = 0.03f * cry_powf(1.f / zm->GetZoomFoVScale(zm->GetCurrentStep()), 1.5f);
		Ang3 smoothedAngles = weaponAngles;
		float yawPitchDecay = powf(2.f, -gEnv->pSystem->GetITimer()->GetFrameTime() / factor);
		// Include the final return frame, when the grip is already back on the controllers.
		if (m_offHandWeapon == weapon->GetEntityId())
			yawPitchDecay *= 1.f - m_stabilizedGrip.releaseProgress;
		smoothedAngles.z = weaponAngles.z + GetAngleDifference360(m_smoothedWeaponAngles.z, weaponAngles.z) * yawPitchDecay;
		smoothedAngles.x = weaponAngles.x + GetAngleDifference360(m_smoothedWeaponAngles.x, weaponAngles.x) * yawPitchDecay;
		weaponAngles = smoothedAngles;
	}

	m_smoothedWeaponAngles = weaponAngles;
	weaponPosition += WeaponCollisionOffset(*weapon, Matrix34::CreateRotationXYZ(weaponAngles, weaponPosition), true);
}

Matrix34 VRManager::StageToPlayer(const Matrix34& pose) const
{
	const Matrix33 reference = GetReferenceTransform();
	Matrix34 result = reference * Matrix33(pose);
	result.SetTranslation(reference * (pose.GetTranslation() - m_referencePosition));
	return result;
}

Matrix34 VRManager::GetControllerTransform(int side)
{
	return StageToPlayer(gXR->GetInput()->GetControllerTransform(side));
}

namespace
{
	bool CanCollideWithWorld(CPlayer* player)
	{
		return player && gEnv->pPhysicalWorld && gXR->ArePosesValid()
			&& !gEnv->pSystem->IsSerializingFile() && !g_pGame->GetMenu()->IsLoadingScreenActive()
			&& !g_pGame->GetMenu()->IsMenuActive() && !player->IsThirdPerson()
			&& !g_pGame->GetIGameFramework()->GetIViewSystem()->IsPlayingCutScene()
			&& player->CanUseVRWeaponSlots();
	}

	// Start inside the player's collider. A tracked head or shoulder can be beyond the wall.
	Vec3 ReachOrigin(const Matrix34& base)
	{
		return base.GetTranslation() + Vec3(0, 0, max(0.15f, gXR->GetHmdTransform().GetTranslation().z - 0.22f));
	}

	int GetReachSkipEntities(CPlayer& player, IEntity* item, IPhysicalEntity* (&skip)[3])
	{
		// The living collider and the skeleton used for hit detection can be separate bodies.
		IEntity* owner = player.GetEntity();
		IPhysicalEntity* body = owner->GetPhysics();
		ICharacterInstance* character = owner->GetCharacter(0);
		ISkeletonPose* pose = character ? character->GetISkeletonPose() : nullptr;
		IPhysicalEntity* skeleton = pose ? pose->GetCharacterPhysics() : nullptr;
		IPhysicalEntity* held = item ? item->GetPhysics() : nullptr;
		int count = 0;
		if (body)
			skip[count++] = body;
		if (skeleton && skeleton != body)
			skip[count++] = skeleton;
		if (held && held != body && held != skeleton)
			skip[count++] = held;
		return count;
	}

	VRPhysics::WeaponShape LocalWeaponShape(CWeapon& weapon)
	{
		VRPhysics::WeaponShape shape;
		shape.grip = weapon.GetInverseGripTransform().GetInvertedFast().GetTranslation();
		shape.tip = weapon.GetSlotHelperPos(CItem::eIGS_FirstPerson, "weapon_term", false);
		const Vec3 barrel = shape.tip - shape.grip;
		if (shape.tip.IsZero() || barrel.y <= 0.f || barrel.len2() >= sqr(2.f))
		{
			shape.tip = shape.rear = shape.grip;
			return shape;
		}
		// Follow the bore. The stock and suppressor have no common end helpers.
		shape.rear = shape.tip;
		shape.rear.y = shape.grip.y - (barrel.y > 0.32f ? 0.24f : 0.f);
		if (weapon.IsSilencerAttached())
			shape.tip.y += 0.15f;
		return shape;
	}

	Vec3 SlidePastMagazine(CWeapon& weapon, const Vec3& previous, const Vec3& target, float radius, int side)
	{
		if (!weapon.HasVRMagazine())
			return target;
		ICharacterInstance* character = weapon.GetEntity()->GetCharacter(CItem::eIGS_FirstPerson);
		ISkeletonPose* pose = character ? character->GetISkeletonPose() : nullptr;
		if (!pose)
			return target;

		// These magazines are skinned to the FP model, including both SOCOM rigs.
		const auto type = weapon.GetEntity()->GetClass();
		const bool smg = strcmp(type->GetName(), "SMG") == 0;
		const bool dsg = strcmp(type->GetName(), "DSG1") == 0;
		if (type == CItem::sSOCOMClass || smg || dsg)
		{
			const int bottom = pose->GetJointIDByName(smg ? "mag_01" : dsg ? "magazine_term" : "Magazine_Base");
			const int top = pose->GetJointIDByName(smg ? "mag" : dsg ? "magazine" : "Magazine_Top");
			if (bottom >= 0 && top >= 0)
			{
				const Lineseg axis(pose->GetAbsJointByID(bottom).t, pose->GetAbsJointByID(top).t);
				if ((axis.end - axis.start).len2() > 1e-6f)
					return VRPhysics::SlidePalm(previous, target, axis, radius + 0.02f, side);
			}
			return target;
		}

		// Use the same animated socket and geometry as manual magazine extraction.
		IAttachmentManager* attachments = character->GetIAttachmentManager();
		IAttachment* magazine = attachments ? attachments->GetInterfaceByName("magazine") : nullptr;
		if (!magazine || magazine->IsAttachmentHidden())
			return target;
		IAttachmentObject* binding = magazine->GetIAttachmentObject();
		IStatObj* mesh = binding ? binding->GetIStatObj() : nullptr;
		if (!mesh || mesh->IsDefaultObject())
			return target;
		const int joint = pose->GetJointIDByName("magazine");
		const QuatT socket = joint >= 0 ? pose->GetAbsJointByID(joint) * magazine->GetAttRelativeDefault()
			: magazine->GetAttModelRelative();
		return VRPhysics::SlidePalmBox(previous, target, socket, mesh->GetAABB(), radius);
	}
}

Vec3 VRManager::ResolvePalmContact(CWeapon& weapon, int side, const Vec3& desired, bool record)
{
	auto& contact = m_handContact[side];
	const auto type = weapon.GetEntity()->GetClass();
	if (!contact.valid || !g_pGameCVars->vr_hand_collision || type == CItem::sFistsClass
		|| type == CItem::sOffHandClass || type == CItem::sBinocularsClass)
	{
		if (record)
			contact.weapon = 0;
		return desired;
	}

	const auto shape = LocalWeaponShape(weapon);
	const Vec3 previous = contact.weapon == weapon.GetEntityId() ? contact.palmInWeapon : desired;
	const float radius = IsHoldingGrenade(side) ? VRPhysics::PalmRadius : 0.055f;
	Vec3 reached = desired;
	if ((shape.tip - shape.rear).len2() > 1e-6f)
		reached = VRPhysics::SlidePalm(previous, reached, Lineseg(shape.rear, shape.tip), radius + 0.045f, side);
	reached = VRPhysics::SlidePalm(previous, reached, Lineseg(shape.grip, shape.grip + Vec3(0, 0, 0.06f)), radius + 0.035f, side);
	reached = SlidePastMagazine(weapon, previous, reached, radius, side);
	// Grenade input predicts the release point. Only the displayed wrist advances the history.
	if (record)
	{
		contact.weapon = weapon.GetEntityId();
		contact.palmInWeapon = reached;
	}
	return reached;
}

void VRManager::UpdateFirstPersonDepth()
{
	CPlayer* player = GetLocalPlayer();
	if (!CanCollideWithWorld(player) || gVRRenderer->AreBinocularsActive() || !gVRRenderer->ShouldRenderVR())
		return;

	CWeapon* weapon = player->GetWeapon(player->GetCurrentItemId());
	if (!weapon || weapon->IsMounted() || weapon->GetOwnerActor() != player)
		return;

	// The first-person weapon slot and the standalone props all use slot zero.
	constexpr int slot = CItem::eIGS_FirstPerson;
	static_assert(slot == 0);
	auto visible = [&](IEntity* entity)
	{
		return entity && !entity->IsHidden() && (entity->GetSlotFlags(slot) & ENTITY_SLOT_RENDER);
	};
	auto setNear = [&](IEntity* entity, bool useNear)
	{
		const uint32 flags = entity->GetSlotFlags(slot);
		const uint32 target = useNear ? flags | ENTITY_SLOT_RENDER_NEAREST : flags & ~ENTITY_SLOT_RENDER_NEAREST;
		if (target != flags)
			entity->SetSlotFlags(slot, target);
	};

	// A world-aligned box around a rotated rifle includes empty space beside
	// the barrel. Test the actual lines of sight from the shared eye centre.
	const Vec3 head = GetBaseVRTransform(true).TransformPoint(
		(GetEyeTransform(0).GetTranslation() + GetEyeTransform(1).GetTranslation()) * 0.5f);
	IPhysicalEntity* skip[3];
	const int count = GetReachSkipEntities(*player, weapon->GetEntity(), skip);
	auto blocked = [&](IEntity* entity, const Vec3& start, const Vec3& end)
	{
		// Stay inside the 5 cm barrel clearance when resting on a ledge.
		const float radius = (entity->GetSlotFlags(slot) & ENTITY_SLOT_RENDER_NEAREST) ? 0.03f : 0.04f;
		float distance;
		return VRPhysics::SweepSphere(start, end - start, radius, skip, count, distance);
	};
	auto weaponBlocked = [&](CWeapon& gun)
	{
		IEntity* entity = gun.GetEntity();
		const Matrix34& world = entity->GetWorldTM();
		const VRPhysics::WeaponShape shape = LocalWeaponShape(gun);
		const Vec3 grip = world.TransformPoint(shape.grip);
		if (blocked(entity, head, grip))
			return true;
		if (shape.tip != shape.rear)
		{
			// A narrow post can cross the barrel between the two sight lines.
			const Vec3 tip = world.TransformPoint(shape.tip);
			const Vec3 rear = world.TransformPoint(shape.rear);
			if (blocked(entity, head, tip) || blocked(entity, head, rear) || blocked(entity, rear, tip))
				return true;
		}

		// A free hand may be well away from the gun, including during reload.
		ICharacterInstance* rig = entity->GetCharacter(slot);
		ISkeletonPose* pose = rig ? rig->GetISkeletonPose() : nullptr;
		if (pose)
		{
			const Matrix34& model = entity->GetSlotWorldTM(slot);
			for (const char* name : { "hand_L", "hand_R" })
			{
				const int joint = pose->GetJointIDByName(name);
				if (joint >= 0 && blocked(entity, head, model.TransformPoint(pose->GetAbsJointByID(joint).t)))
					return true;
			}
		}
		return false;
	};
	CWeapon* guns[] = { weapon, player->GetWeapon(weapon->GetDualWieldSlaveId()) };
	bool clear = true;
	for (CWeapon*& gun : guns)
	{
		if (!gun || !visible(gun->GetEntity()))
			gun = nullptr;
		else if (clear && weaponBlocked(*gun))
			clear = false;
	}

	// Keep held models in the same pass as the hands. A pouch against cover
	// must never switch the rifle or the other pistol to world depth.
	auto propClear = [&](IEntity* entity)
	{
		IStatObj* mesh = entity->GetStatObj(slot);
		return mesh && !blocked(entity, head, entity->GetSlotWorldTM(slot).TransformPoint(mesh->GetAABB().GetCenter()));
	};
	IEntity* grenade = gEnv->pEntitySystem->GetEntity(m_grenadeModel);
	IEntity* held[] = { gEnv->pEntitySystem->GetEntity(m_reloadMagazineModel), m_grenadeHand >= 0 ? grenade : nullptr };
	IEntity* belt[] = { gEnv->pEntitySystem->GetEntity(m_reloadPouchModel), m_grenadeHand < 0 ? grenade : nullptr };
	for (IEntity* part : held)
		if (visible(part))
			clear = clear && propClear(part);
	for (CWeapon* gun : guns)
		if (gun)
			setNear(gun->GetEntity(), clear);
	for (IEntity* part : held)
		if (visible(part))
			setNear(part, clear);
	for (IEntity* part : belt)
		if (visible(part))
			setNear(part, clear && propClear(part));
}

void VRManager::UpdateHandCollisions(CPlayer* player)
{
	m_handOffset[0].zero();
	m_handOffset[1].zero();
	const bool active = CanCollideWithWorld(player);
	const double now = gXR->GetNextFrameDisplayTime() * 1e-9;
	const Matrix34 base = active ? GetBaseVRTransform(true) : Matrix34(IDENTITY);
	const bool reset = !active || now < m_contactTime || now - m_contactTime > 0.25
		|| (base.GetTranslation() - m_contactBase).len2() > sqr(1.f);
	m_contactTime = now;
	m_contactBase = base.GetTranslation();
	// Weapon slots are master/slave, independent of which hand holds each gun.
	if (reset || !g_pGameCVars->vr_weapon_collision)
		for (auto& weapon : m_weaponContact)
			weapon = WeaponContact{};
	for (int side = 0; side < 2; ++side)
	{
		if (reset || !g_pGameCVars->vr_hand_collision || !gXR->GetInput()->HasControllerPose(side))
			m_handContact[side] = HandContact{};
	}
	if (!active || !g_pGameCVars->vr_hand_collision)
		return;

	CWeapon* offHand = player->GetWeaponByClass(CItem::sOffHandClass);
	const EntityId heldId = offHand ? offHand->GetHeldEntityId() : 0;
	IEntity* held = heldId ? gEnv->pEntitySystem->GetEntity(heldId) : nullptr;
	IPhysicalEntity* skip[3];
	const int count = GetReachSkipEntities(*player, held, skip);

	// Share the correction between IK, pickups, grenade release and manual reload.
	// Keep raw tracking intact for gestures, velocities and the two-hand aiming axis.
	const Matrix34 toPlayer = base.GetInvertedFast();
	const Vec3 from = ReachOrigin(base);
	for (int side = 0; side < 2; ++side)
	{
		if (!gXR->GetInput()->HasControllerPose(side))
			continue;
		const Vec3 hand = base.TransformPoint(GetControllerTransform(side).GetTranslation());
		auto& contact = m_handContact[side];
		contact.world = VRPhysics::Reach(contact.valid ? contact.world : from, hand, VRPhysics::PalmRadius, skip, count);
		contact.valid = true;
		m_handOffset[side] = toPlayer.TransformVector(contact.world - hand);
	}
}

Vec3 VRManager::WeaponCollisionOffset(CWeapon& weapon, const Matrix34& pose, bool record)
{
	CPlayer* player = GetLocalPlayer();
	IEntity* entity = weapon.GetEntity();
	if (!g_pGameCVars->vr_weapon_collision || !CanCollideWithWorld(player) || weapon.GetOwnerActor() != player
		|| weapon.IsMounted() || entity->GetClass() == CItem::sFistsClass || entity->GetClass() == CItem::sOffHandClass
		|| entity->GetClass() == CItem::sBinocularsClass)
		return Vec3(ZERO);

	IPhysicalEntity* skip[3];
	const int count = GetReachSkipEntities(*player, entity, skip);

	auto& contact = m_weaponContact[weapon.IsDualWieldSlave() ? 1 : 0];
	VRPhysics::WeaponShape shape = LocalWeaponShape(weapon);
	shape.grip = pose.TransformPoint(shape.grip);
	shape.rear = pose.TransformPoint(shape.rear);
	shape.tip = pose.TransformPoint(shape.tip);
	const Vec3 grip = shape.grip;
	if (contact.id == weapon.GetEntityId() && m_contactTime - contact.time < 0.25)
	{
		shape.Translate(VRPhysics::MoveWeapon(contact.shape, shape, skip, count));
	}
	else
	{
		// Only seed from the body on equip or after a tracking discontinuity.
		const Vec3 from = ReachOrigin(GetBaseVRTransform(true));
		shape.Translate(VRPhysics::Reach(from, grip, VRPhysics::PalmRadius, skip, count) - grip);
		shape.Translate(VRPhysics::Reach(shape.grip, shape.rear, VRPhysics::BarrelRadius, skip, count) - shape.rear);
		shape.Translate(VRPhysics::Reach(shape.grip, shape.tip, VRPhysics::BarrelRadius, skip, count) - shape.tip);
	}
	// Input can preview a reload or a regrip before the FP pose is committed.
	if (record)
		contact = { weapon.GetEntityId(), shape, m_contactTime };
	return shape.grip - grip;
}

void VRManager::ModifyWeaponPositions(CPlayer* player, SPlayerStats& stats)
{
	const WeaponContact previous[] = { m_weaponContact[0], m_weaponContact[1] };
	ModifyWeaponPosition(player, stats.FPWeaponAngles, stats.FPWeaponPos, false);
	ModifyWeaponPosition(player, stats.FPSecWeaponAngles, stats.FPSecWeaponPos, true);

	// A single drawn slave can also supply the primary pose. Only resolve a pair
	// when both independent pistols supplied their own poses this frame.
	auto& a = m_weaponContact[0];
	auto& b = m_weaponContact[1];
	if (!a.id || !b.id || a.id == b.id || a.time != m_contactTime || b.time != m_contactTime
		|| !g_pGameCVars->vr_weapon_collision || !CanCollideWithWorld(player) || IsWeaponMenuActive())
		return;
	const int side = GetPistolHand(a.id);
	if (side < 0 || GetPistolHand(b.id) != 1 - side)
		return;

	auto start = [&](int slot)
	{
		const auto& last = previous[slot];
		const auto& current = m_weaponContact[slot];
		return last.id == current.id && m_contactTime - last.time < 0.25 ? last.shape : current.shape;
	};
	const auto fromA = start(0), fromB = start(1);
	const Vec3 outward = GetBaseVRTransform(true).GetColumn0() * (side ? 1.f : -1.f);
	for (int pass = 0; pass < 3; ++pass)
	{
		Vec3 moveA, moveB;
		if (!VRPhysics::PistolContact(fromA, a.shape, fromB, b.shape, outward, moveA, moveB))
			break;
		auto move = [&](WeaponContact& contact, Vec3& position, Vec3 offset)
		{
			if (offset.IsZero())
				return Vec3(ZERO);
			IPhysicalEntity* skip[3];
			const int count = GetReachSkipEntities(*player, gEnv->pEntitySystem->GetEntity(contact.id), skip);
			auto target = contact.shape;
			target.Translate(offset);
			const Vec3 blocked = VRPhysics::MoveWeapon(contact.shape, target, skip, count);
			offset += blocked;
			contact.shape.Translate(offset);
			position += offset;
			return blocked;
		};
		// If a wall prevents one pistol from yielding, carry that part of
		// the separation over to the other pistol.
		const Vec3 blockedA = move(a, stats.FPWeaponPos, moveA);
		const Vec3 blockedB = move(b, stats.FPSecWeaponPos, moveB + blockedA);
		move(a, stats.FPWeaponPos, blockedB);
	}
}

Matrix34 VRManager::GetWorldControllerTransform(int side)
{
	Matrix34 controllerTransform = GetControllerTransform(side);
	controllerTransform.AddTranslation(m_handOffset[clamp_tpl(side, 0, 1)]);
	Matrix34 baseTransform = GetBaseVRTransform(true);
	return baseTransform * controllerTransform;
}

Matrix34 VRManager::GetControllerWeaponTransform(int side)
{
	Matrix34 grip = StageToPlayer(gXR->GetInput()->GetControllerWeaponTransform(side));
	grip.AddTranslation(m_handOffset[clamp_tpl(side, 0, 1)]);
	return grip;
}

Matrix34 VRManager::GetTwoHandGripInStage(const CWeapon& weapon, int weaponHand) const
{
	OpenXRInput* input = gXR->GetInput();
	// A supported pistol still points along the firing hand.
	if (weapon.GetEntity()->GetClass() == CItem::sSOCOMClass)
		return input->GetControllerWeaponTransform(weaponHand);

	Matrix34 mainHandTransform = input->GetControllerTransform(weaponHand);
	const Matrix34 offHandTransform = input->GetControllerTransform(1 - weaponHand);

	// Coincident controllers or a parallel grip axis cannot define a rotation.
	// Fall back to the firing hand instead of feeding a singular basis to the filter.
	Vec3 fwd = offHandTransform.GetTranslation() - mainHandTransform.GetTranslation();
	Vec3 up = mainHandTransform.GetColumn0().Cross(fwd);
	if (fwd.NormalizeSafe() < 0.001f || up.NormalizeSafe() < 0.001f)
		return input->GetControllerWeaponTransform(weaponHand);
	const Vec3 right = fwd.Cross(up).GetNormalized();
	mainHandTransform.SetFromVectors(right, fwd, up, mainHandTransform.GetTranslation());

	// Weapon bones are offset to what our grip pose is, so we need to rotate the pose a bit
	Matrix33 correction = Matrix33::CreateRotationX(-gf_PI/2) * Matrix33::CreateRotationY(-gf_PI/2);

	return mainHandTransform * correction;
}

void VRManager::UpdateWeaponInertia(CPlayer* player)
{
	CWeapon* weapon = player && m_grippedWeapon && player->GetCurrentItemId() == m_grippedWeapon
		? player->GetWeapon(m_grippedWeapon) : nullptr;
	const CNanoSuit* suit = player ? player->GetNanoSuit() : nullptr;
	const int hand = GetHandSide(m_mainHandReleased ? OFF_HAND : WEAPON_HAND);
	const bool twoHands = !m_mainHandReleased && m_offHandWeapon == m_grippedWeapon;
	OpenXRInput* input = gXR->GetInput();
	auto& grip = m_weaponInertia;
	if (!weapon || strcmp(weapon->GetEntity()->GetClass()->GetName(), "FY71") != 0
		|| weapon->IsModifying() || weapon->IsMounted() || (suit && suit->GetMode() == NANOMODE_SPEED)
		|| !gXR->ArePosesValid() || !input->HasControllerPose(hand) || (twoHands && !input->HasControllerPose(1 - hand)))
	{
		grip.valid = false;
		return;
	}

	// Sample once before reload and rendering. Only rotation trails the physical grip.
	if (grip.weapon != m_grippedWeapon || grip.hand != hand || grip.twoHands != twoHands)
		grip.valid = false;
	grip.weapon = m_grippedWeapon;
	grip.hand = hand;
	grip.twoHands = twoHands;
	const QuatT target(twoHands ? GetTwoHandGripInStage(*weapon, hand) : input->GetControllerWeaponTransform(hand));
	const float responseSeconds = twoHands ? 0.020f : 0.040f;
	grip.Update(target.q, target.t, gEnv->pTimer->GetRealFrameTime(), 1.f / responseSeconds, 0.f, 0.f, 0.f, 0.f);
}

Matrix34 VRManager::GetWeaponGripInStage(const CWeapon& weapon, int hand, bool twoHands) const
{
	const auto& grip = m_weaponInertia;
	if (grip.valid && grip.weapon == weapon.GetEntityId() && grip.hand == hand && grip.twoHands == twoHands)
		return Matrix34(QuatT(grip.rotation, grip.position));
	return twoHands ? GetTwoHandGripInStage(weapon, hand) : gXR->GetInput()->GetControllerWeaponTransform(hand);
}

Matrix34 VRManager::GetWeaponGripInPlayer(const CWeapon& weapon, int hand) const
{
	const bool twoHands = !m_mainHandReleased && m_offHandWeapon == weapon.GetEntityId();
	const Matrix34 grip = twoHands && m_stabilizedGrip.valid
		? Matrix34(QuatT(m_stabilizedGrip.rotation, m_stabilizedGrip.position))
		: GetWeaponGripInStage(weapon, hand, twoHands);
	Matrix34 pose = StageToPlayer(grip);
	pose.AddTranslation(m_handOffset[clamp_tpl(hand, 0, 1)]);
	if (twoHands && weapon.GetEntity()->GetClass() != CItem::sSOCOMClass && weapon.GetTwoHandYawOffset() != 0)
	{
		const float dir = hand == 1 ? 1.f : -1.f;
		pose = pose * Matrix34::CreateRotationY(dir * DEG2RAD(weapon.GetTwoHandYawOffset()));
	}
	return pose;
}

void VRManager::StabilizedGrip::Track(const QuatT& grip, float dt, float smoothingMs, float sensitivity, float radius)
{
	if (!valid || releaseProgress > 0.f || dt > 0.25f)
	{
		// A second squeeze during the return starts at the currently visible aim.
		gripStart = grip.q;
		aimStart.q = valid && dt <= 0.25f ? rotation : grip.q;
		releaseProgress = rotationFollow = positionFollow = 0.f;
	}

	// Scale displacement from the press, independent of how long the hands stay still.
	const Quat delta = grip.q * gripStart.GetInverted();
	const Quat target = Quat::CreateSlerp(Quat(IDENTITY), delta, sensitivity) * aimStart.q;
	if (fabsf(delta.w) < 0.707107f)
	{
		// Rebase large physical turns before the shortest arc reverses at 180 degrees.
		gripStart = grip.q;
		aimStart.q = target;
	}

	// Keep the hold radius in hand degrees and let the handle follow translations promptly.
	const float rate = 1000.f / max(0.01f, smoothingMs);
	Update(target, grip.t, dt, rate, 1.5f * rate, max(rate, 1000.f / 35.f),
		radius * sensitivity, 0.0015f * (radius / 0.12f));
}

void VRManager::StabilizedGrip::Release(const QuatT& grip, float dt)
{
	if (releaseProgress == 0.f)
		aimStart = QuatT(rotation, position);
	releaseProgress = min(1.f, releaseProgress + dt / 0.2f);
	const float t = releaseProgress;
	const float blend = t * t * (3.f - 2.f * t);
	rotation = Quat::CreateSlerp(aimStart.q, grip.q, blend);
	position = Vec3::CreateLerp(aimStart.t, grip.t, blend);
	valid = t < 1.f;
}

int VRManager::StabilizeGrip(const QuatT& grip, int support, bool pressed)
{
	struct AimPreset { float smoothingMs, sensitivity, holdDegrees; };
	static constexpr AimPreset presets[] = {
		{   0.f, 1.00f, 0.00f }, // Off
		{ 150.f, 0.50f, 0.08f }, // Medium
		{ 300.f, 0.25f, 0.12f }, // Strong
	};
	const auto& preset = presets[clamp_tpl(g_pGameCVars->vr_weapon_stabilization, 0, int(std::size(presets)) - 1)];
	const float dt = gEnv->pTimer->GetRealFrameTime();
	if (preset.smoothingMs <= 0.f)
		ResetWeaponStabilization();
	else if (pressed)
	{
		m_stabilizedGrip.Track(grip, dt, preset.smoothingMs, preset.sensitivity, preset.holdDegrees);
		return support;
	}
	else if (m_stabilizedGrip.valid)
		m_stabilizedGrip.Release(grip, dt);
	return -1;
}

int VRManager::UpdateWeaponStabilization(const bool (&triggerDown)[2])
{
	int support = -1;
	if (m_offHandWeapon && !m_mainHandReleased)
		support = m_grippedWeapon == m_offHandWeapon ? GetHandSide(OFF_HAND) : GetPistolSupportHand();
	if (support < 0 || (!triggerDown[support] && !m_stabilizedGrip.valid))
	{
		ResetWeaponStabilization();
		return -1;
	}

	CPlayer* player = GetLocalPlayer();
	CWeapon* weapon = player ? player->GetWeapon(m_offHandWeapon) : nullptr;
	if (!weapon || weapon->IsModifying() || !gXR->ArePosesValid()
		|| !gXR->GetInput()->HasControllerPose(0) || !gXR->GetInput()->HasControllerPose(1))
	{
		ResetWeaponStabilization();
		return -1;
	}

	// Sample once per input update, even if both first-person slots render the same SOCOM.
	const QuatT grip(GetWeaponGripInStage(*weapon, 1 - support, true));
	return StabilizeGrip(grip, support, triggerDown[support]);
}

Matrix34 VRManager::GetWorldControllerWeaponTransform(int side)
{
	Matrix34 controllerTransform = GetControllerWeaponTransform(side);
	Matrix34 view = GetBaseVRTransform(true);
	return view * controllerTransform;
}

Quat VRManager::GetMovementControllerQuat()
{
	Matrix34 controllerTransform = GetWorldControllerTransform(g_pGameCVars->vr_movement_hand);
	return Quat(controllerTransform);
}

Vec3 VRManager::GetControllerVelocity(int side, Vec3* angularVelocity)
{
	const Vec3 velocity = gXR->GetInput()->GetControllerVelocity(side, angularVelocity);
	const Matrix33 reference = GetReferenceTransform();
	if (angularVelocity)
		*angularVelocity = reference.TransformVector(*angularVelocity);
	return reference * velocity;
}

Vec3 VRManager::GetControllerWorldVelocity(int side, Vec3* angularVelocity)
{
	const Matrix34 view = GetBaseVRTransform(true);
	Vec3 velocity = view.TransformVector(GetControllerVelocity(side, angularVelocity));
	if (angularVelocity)
		*angularVelocity = view.TransformVector(*angularVelocity);

	// OpenXR only reports motion in the tracking space. Include the player's
	// actual world velocity, including any platform carrying them.
	CPlayer* player = GetLocalPlayer();
	IPhysicalEntity* body = player ? player->GetEntity()->GetPhysics() : nullptr;
	pe_status_living living;
	if (body && body->GetStatus(&living))
		velocity += living.vel;
	return velocity;
}

void VRManager::ModifyPlayerEye(CPlayer* pPlayer, Vec3& eyePosition, Vec3& eyeDirection)
{
	if (g_pGame->GetMenu()->IsMenuActive()
		|| g_pGame->GetHUD()->GetModalHUD()
		|| !gVRRenderer->ShouldRenderVR())
	{
		return;
	}

	if (pPlayer->GetActorStats()->mountedWeaponID || pPlayer->GetLinkedVehicle())
		return;

	CCamera left = gVRRenderer->GetCurrentViewCamera();
	ModifyViewCamera(0, left);
	CCamera right = gVRRenderer->GetCurrentViewCamera();
	ModifyViewCamera(1, right);

	eyePosition = 0.5f * (left.GetPosition() + right.GetPosition());
	eyeDirection = 0.5f * (left.GetViewdir() + right.GetViewdir());
}

Quat VRManager::GetHMDQuat()
{
	return 0.5f * (Quat(GetEyeTransform(0)) + Quat(GetEyeTransform(1)));
}

RectF VRManager::GetEffectiveRenderLimits(int eye)
{
	float l, r, t, b;
	gXR->GetFov(eye, l, r, t, b);
	float verticalFov = max(fabsf(t), fabsf(b));
	auto renderSize = GetRenderSize();
	float horizontalFov = verticalFov * renderSize.x / renderSize.y; //max(fabsf(l), fabsf(r));
	RectF result;
	if (verticalFov > 0)
	{
		result.x = 0.5f + 0.5f * l / horizontalFov;
		result.y = 0.5f - 0.5f * t / verticalFov;
		result.w = 0.5f + 0.5f * r / horizontalFov - result.x;
		result.h = 0.5f - 0.5f * b / verticalFov - result.y;
	}
	else
	{
		result.x = 0;
		result.y = 0;
		result.w = 1;
		result.h = 1;
	}
	return result;
}

Matrix33 VRManager::GetReferenceTransform() const
{
	Ang3 refAngles(0, 0, m_referenceYaw);
	return Matrix33::CreateRotationXYZ(refAngles).GetTransposed();
}

Vec3 VRManager::GetHmdOffset() const
{
	Vec3 position = gXR->GetHmdTransform().GetTranslation();
	position.z = 0;
	return GetReferenceTransform() * (position - m_referencePosition);
}

float VRManager::GetHmdYawOffset() const
{
	Ang3 angles(gXR->GetHmdTransform());
	return angles.z - m_referenceYaw;
}

Matrix34 VRManager::GetBaseVRTransform(bool smooth) const
{
	IViewSystem* system = g_pGame->GetIGameFramework()->GetIViewSystem();
	bool isCutscene = system && system->IsPlayingCutScene();
	CPlayer *pPlayer = GetLocalPlayer();
	bool isNonPlayerView = pPlayer && system && system->GetActiveView() && system->GetActiveView()->GetLinkedId() != pPlayer->GetEntityId();
	bool inVehicle = pPlayer && pPlayer->GetLinkedVehicle();
	bool mountedWeapon = pPlayer && pPlayer->GetActorStats()->mountedWeaponID;

	if (m_mountedGun.weapon && (inVehicle || mountedWeapon) && !isCutscene && !pPlayer->IsThirdPerson())
	{
		Matrix34 base = m_mountedGun.view;
		base.AddTranslation(Vec3(0, 0, -m_hmdReferenceHeight));
		return base;
	}

	if (isCutscene || isNonPlayerView || inVehicle || !pPlayer || mountedWeapon)
	{
		CCamera cam = gVRRenderer->GetCurrentViewCamera();
		Ang3 angles = cam.GetAngles();
		Vec3 position = cam.GetPosition();
		position.z -= m_hmdReferenceHeight;

		// eliminate pitch and roll
		// switch around, because these functions do not agree on which angle is what...
		angles.z = angles.x;
		angles.y = 0;
		angles.x = 0;

		// in cutscenes, do not follow the camera rotation; only snap to new yaw angle if the difference is too big
		m_updatedViewYaw = m_prevViewYaw;

		float yawDiff = angles.z - m_updatedViewYaw;
		if (yawDiff < -gf_PI)
			yawDiff += 2 * gf_PI;
		else if (yawDiff > gf_PI)
			yawDiff -= 2 * gf_PI;

		float maxDiff = g_pGameCVars->vr_cutscenes_angle_snap * gf_PI / 180.f;
		if (g_pGameCVars->vr_cutscenes_2d)
			maxDiff = 0;
		if (yawDiff > maxDiff || yawDiff < -maxDiff)
			m_updatedViewYaw = angles.z;

		if (inVehicle || mountedWeapon)
		{
			// don't use this while in a vehicle, it feels off
			m_updatedViewYaw = angles.z;
		}

		angles.z = m_updatedViewYaw;

		Matrix34 viewMat;
		viewMat.SetRotationXYZ(angles, position);
		return viewMat;
	}

	// use player position and orientation for our base
	Vec3 pos = pPlayer->GetEntity()->GetWorldPos();
	if (smooth)
		pos.z = m_smoothedHeight;
	Ang3 ang = pPlayer->GetEntity()->GetWorldAngles();
	ang.x = ang.y = 0;

	// offset by stance as needed
	EStance physicalStance = pPlayer->GetPhysicalStance();
	const SStanceInfo* curStance = pPlayer->GetStanceInfo(pPlayer->GetStance());
	const SStanceInfo* refStance = pPlayer->GetStanceInfo(STANCE_STAND);
	if (g_pGameCVars->vr_seated_mode)
	{
		pos.z += curStance->viewOffset.z - m_hmdReferenceHeight;
	}
	else if (physicalStance == STANCE_PRONE)
	{
		// nothing to offset here, we'll take the camera height as is
	}
	else if (physicalStance == STANCE_CROUCH)
	{
		if (pPlayer->GetStance() == STANCE_PRONE)
		{
			pos.z -= (pPlayer->GetStanceInfo(STANCE_CROUCH)->viewOffset.z - pPlayer->GetStanceInfo(STANCE_PRONE)->viewOffset.z);
		}
	}
	else if (curStance != refStance)
	{
		pos.z -= (m_hmdReferenceHeight - curStance->viewOffset.z);
	}

	Matrix34 baseMat = Matrix34::CreateRotationXYZ(ang, pos);
	return baseMat;
}

void VRManager::UpdateReferenceOffset(const Vec3& offset)
{
	// added offset is in player space, convert back to raw HMD space
	Vec3 rawOffset = GetReferenceTransform().GetTransposed() * offset;
	rawOffset.z = 0;
	m_referencePosition += rawOffset;
}

void VRManager::UpdateReferenceYaw(float yaw)
{
	m_referenceYaw += yaw;
}

Matrix34 VRManager::GetEyeTransform(int eye) const
{
	Matrix34 rawEye = gXR->GetRenderEyeTransform(eye);
	Vec3 position = GetReferenceTransform() * (rawEye.GetTranslation() - m_referencePosition);
	Ang3 angles(rawEye);
	angles.z -= m_referenceYaw;
	return Matrix34::CreateRotationXYZ(angles, position);
}

void VRManager::UpdateBinocularProjection()
{
	// Both eye passes, the reticle and the compositor must agree on one sample.
	const Vec2i size = GetRenderSize();
	const float aspect = float(size.x) / size.y;
	const float zoomScale = GetBinocularZoomScale();
	const Matrix34 eyes[2] = { gXR->GetRenderEyeTransform(0), gXR->GetRenderEyeTransform(1) };
	const Vec3 center = 0.5f * (eyes[0].GetTranslation() + eyes[1].GetTranslation());
	const Quat head = Quat::CreateSlerp(Quat(eyes[0]), Quat(eyes[1]), 0.5f);
	const float halfIPD = (eyes[1].GetTranslation() - center).GetLength();
	BinocularProjection& optics = m_binocularProjection;
	UpdateBinocularPose(head, center, zoomScale, clamp_tpl(g_pGameCVars->vr_binocular_hold_deg, 0.f, 0.25f));
	const Matrix34 aim = GetBaseVRTransform(true) * GetBinocularCenterTransform();
	const Vec3 origin = aim.GetTranslation();
	const Vec3 forward = aim.GetColumn1();
	CPlayer* player = GetLocalPlayer();
	IPhysicalEntity* skip = player ? player->GetEntity()->GetPhysics() : nullptr;
	ray_hit hit;
	const bool found = gEnv->pPhysicalWorld->RayWorldIntersection(origin, 300.f * forward,
		ent_all, 13 & rwi_pierceability_mask, &hit, 1, &skip, skip ? 1 : 0) != 0;
	// Set the scene's disparity offset from zoom alone. Aiming at another
	// object must not pull the entire landscape closer to the viewer.
	const float nearLimit = clamp_tpl(g_pGameCVars->vr_binocular_distance, 1.f, 20.f);
	const float horizon8x = clamp_tpl(g_pGameCVars->vr_binocular_horizon, 24.f, 80.f);
	const float zoomFraction = clamp_tpl((1.f / zoomScale - 1.f) / 7.f, 0.f, 1.f);
	const float baseHorizon = max(1.f / 80.f, zoomFraction / horizon8x);
	const float depthScale = clamp_tpl(g_pGameCVars->vr_binocular_depth, 0.f, 1.f);
	// Compress stereo around the tested 60-70 m viewing range. Restore the
	// disparity removed at 64 m so toggling reduction leaves that target in place.
	// Use a fixed reference to keep the landscape independent of the aiming ray.
	const float referenceRange = 64.f;
	const float reduction = g_pGameCVars->vr_binocular_zoom_reduction ? 0.5f * zoomFraction : 0.f;
	const float referenceDisparity = min(depthScale / referenceRange, 1.f / nearLimit - baseHorizon);
	const float horizon = baseHorizon + reduction * referenceDisparity;
	const float inverseRange = found && hit.dist > 0.f ? 1.f / max(0.01f, hit.dist) : 0.f;
	// Apply the same effective depth to camera separation and the reticle.
	const float available = 1.f / nearLimit - horizon;
	const float strength = min(depthScale * (1.f - reduction), available / max(available, inverseRange));
	optics.eyeOffset = halfIPD * strength * zoomScale;

	// Follow the projected target with the HUD. Only the reticle depth is filtered.
	const float target = horizon + strength * inverseRange;
	const float blend = 1.f - expf(-gEnv->pTimer->GetRealFrameTime() / 0.15f);
	if (m_binocularInverseDepth == 0.f)
		m_binocularInverseDepth = target;
	else
		m_binocularInverseDepth += (target - m_binocularInverseDepth) * blend;
	optics.distance = 1.f / m_binocularInverseDepth;
	optics.height = optics.distance / aspect;
	optics.hudPose = Matrix34::Create(Vec3(1.f, 1.f, 1.f), head, center + head.GetColumn1() * optics.distance);

	float halfHeight = 0.f;
	for (int eye = 0; eye < 2; ++eye)
	{
		// Cancel HUD motion in the scene projection, retaining the per-eye
		// alignment and the constant horizon disparity during focus transitions.
		const Vec3 dot = head.GetInverted() * (optics.hudPose.GetTranslation() - eyes[eye].GetTranslation());
		const float correction = (eye ? halfIPD : -halfIPD) * (m_binocularInverseDepth - horizon);
		optics.centerTan[eye] = Vec2(dot.x / dot.y + correction, dot.z / dot.y);

		// Fit every corner of the native (possibly canted) frustum in the common
		// orientation. Reserve the full shift range so focusing never changes zoom.
		float l, r, t, b;
		gXR->GetFov(eye, l, r, t, b);
		const Quat relative = head.GetInverted() * Quat(eyes[eye]);
		for (int corner = 0; corner < 4; ++corner)
		{
			const Vec3 ray = relative * Vec3((corner & 1) ? r : l, 1.f, (corner & 2) ? t : b);
			const float depth = max(0.01f, ray.y);
			const float x = fabsf(ray.x / depth) + 2.f * halfIPD / nearLimit;
			const float y = fabsf(ray.z / depth) + halfIPD / nearLimit;
			halfHeight = max(halfHeight, max(x / aspect, y));
		}
	}
	halfHeight *= 1.03f; // small margin for late head rotation
	optics.halfFovTan = Vec2(halfHeight * aspect, halfHeight);
	optics.verticalFov = 2.f * atanf(halfHeight * zoomScale);
}

Matrix34 VRManager::GetBinocularEyeTransform(int eye) const
{
	if (m_binocularView.valid && gVRRenderer->GetRenderMode() == RM_BINOCULARS)
	{
		Matrix34 view = GetBinocularCenterTransform();
		const float offset = eye == 0 ? -m_binocularProjection.eyeOffset : m_binocularProjection.eyeOffset;
		view.SetTranslation(view.GetTranslation() + view.GetColumn0() * offset);
		return view;
	}

	Matrix34 left = GetEyeTransform(0);
	Matrix34 right = GetEyeTransform(1);
	Matrix34 result = eye == 0 ? left : right;
	Vec3 center = (left.GetTranslation() + right.GetTranslation()) * 0.5f;
	Quat headRotation = Quat::CreateSlerp(Quat(left), Quat(right), 0.5f);
	const Quat rotationOffset = m_binocularView.valid
		? Quat(GetReferenceTransform()) * m_binocularView.rotation * headRotation.GetInverted()
		: Quat(IDENTITY);

	// Scale the stereo baseline with the projection so that magnification
	// preserves the approximate apparent depth of objects.
	float zoomScale = GetBinocularZoomScale();
	Quat eyeRotation = Quat::CreateSlerp(headRotation, Quat(result), zoomScale);
	Vec3 position = center + rotationOffset * ((result.GetTranslation() - center) * zoomScale);
	return Matrix34::Create(Vec3(1.f, 1.f, 1.f), rotationOffset * eyeRotation, position);
}

float VRManager::GetBinocularZoomScale() const
{
	CPlayer* player = GetLocalPlayer();
	if (player && player->GetActorParams())
		return clamp_tpl(player->GetActorParams()->viewFoVScale, 0.01f, 1.f);
	return 1.f;
}

EStance VRManager::GetPhysicalStance() const
{
	CPlayer *pPlayer = GetLocalPlayer();
	if (!pPlayer || g_pGameCVars->vr_seated_mode)
		return STANCE_STAND;

	float physicalHeight = gXR->GetHmdTransform().GetTranslation().z;
	if (physicalHeight <= pPlayer->GetStanceInfo(STANCE_PRONE)->viewOffset.z + 0.15f)
		return STANCE_PRONE;
	if (physicalHeight <= pPlayer->GetStanceInfo(STANCE_CROUCH)->viewOffset.z + 0.2f)
		return STANCE_CROUCH;
	return STANCE_STAND;
}

void VRManager::UpdateViewDistance()
{
	const float fov = gXR->GetSymmetricVerticalFov();
	if (fov <= 0.f)
		return;

	// Changing a ratio rebuilds visibility data. Ignore small fluctuations in headset FOV.
	const int percent = clamp_tpl(g_pGameCVars->vr_view_distance_percent, 100, 200);
	const bool changed = percent != m_viewDistancePercent || fabsf(fov - m_viewDistanceFov) > DEG2RAD(0.1f);
	if (changed)
	{
		m_viewDistanceFov = fov;
		m_viewDistancePercent = percent;
	}

	// CryEngine 2 multiplies distance by this zoom factor before testing visibility.
	const float zoom = 0.001f + 0.999f * (RAD2DEG(m_viewDistanceFov) / 60.f);
	const float scale = zoom * (percent / 100.f);
	bool updated = false;
	for (auto& ratio : m_viewDistanceRatios)
	{
		if (!ratio.cvar)
			continue;

		// A graphics preset or console edit can replace any subset of the three base values.
		const float current = ratio.cvar->GetFVal();
		if (current != ratio.applied)
			ratio.base = current;
		else if (!changed)
			continue;

		// CryEngine compares the float CVar with a truncated cache. A fractional
		// value makes it re-register scene objects on every update.
		const float target = roundf(ratio.base * scale);
		if (target != current)
			ratio.cvar->Set(target);
		ratio.applied = ratio.cvar->GetFVal();
		updated = true;
	}

	if (updated)
		CryLogAlways("[VR] View distance at %.1f deg vertical FOV, %d%%: objects %.1f, detail %.1f, vegetation %.1f",
			RAD2DEG(m_viewDistanceFov), percent, m_viewDistanceRatios[0].applied,
			m_viewDistanceRatios[1].applied, m_viewDistanceRatios[2].applied);
}

void VRManager::Update()
{
	UpdateViewDistance();
	UpdateOffHandRayQuery();

	gXR->SetHudVisibility(true);

	if ((g_pGame->GetMenu()->IsMenuActive() || gEnv->pConsole->IsOpened()) || g_pGame->GetMenu()->IsLoadingScreenActive())
	{
		if (!m_wasInMenu)
		{
			m_wasInMenu = true;
			RecalibrateView();
		}
		SetHudInFrontOfPlayer();
		return;
	}

	if (m_wasInMenu)
	{
		m_wasInMenu = false;
		RecalibrateView();
	}

	if (!m_rightPistolSupportReady && GetHeldPistol(0) && !GetHeldPistol(1))
		SampleRightPistolSupportPose();

	bool showHudFixed= g_pGame->GetHUD() && g_pGame->GetHUD()->ShouldDisplayHUDFixed();
	CPlayer* player = GetLocalPlayer();
	CWeapon* weapon = player ? player->GetWeapon(player->GetCurrentItemId()) : nullptr;
	bool isWeaponZoom = weapon && (weapon->IsZoomed() || weapon->IsZooming());
	if (gVRRenderer->AreBinocularsActive())
	{
		if (g_pGame->GetIGameFramework()->GetIViewSystem()->IsPlayingCutScene())
			SetHudInFrontOfPlayer();
		else if (gVRRenderer->GetRenderMode() == RM_BINOCULARS)
		{
			SetHudAttachedToHead(m_binocularProjection.distance);
			if (g_pGameCVars->vr_binocular_hide_overlay && g_pGame->GetHUD() && !g_pGame->GetHUD()->GetModalHUD())
				gXR->SetHudVisibility(false);
		}
		else
			SetHudAttachedToHead(20.f);
	}
	else if (isWeaponZoom)
		SetHudInFrontOfPlayer();
	else if (gVRRenderer->ShouldRenderVR() && !showHudFixed)
	{
		gXR->SetHudVisibility(g_pGameCVars->vr_hide_hud == 0);
		if (!MountedGunId() && player && (player->GetLinkedVehicle() || player->GetActorStats()->mountedWeaponID))
			SetVehicleHud();
		else
			SetHudAttachedToHead();
	}
	else
		SetHudInFrontOfPlayer();
}

bool VRManager::RecalibrateView()
{
	if (!gXR->ArePosesValid())
		return false;

	m_binocularView.valid = false;
	m_weaponInertia.valid = false;
	ResetWeaponStabilization();
	Matrix34 hmdTransform = Matrix34(gXR->GetHmdTransform());

	m_referencePosition = hmdTransform.GetTranslation();
	m_referencePosition.z = 0;
	m_hmdReferenceHeight = hmdTransform.GetTranslation().z;

	Ang3 angles;
	angles.SetAnglesXYZ((Matrix33)hmdTransform);
	m_referenceYaw = angles.z;

	// recalibrate menu positioning
	angles.x = angles.y = 0;
	//angles.z += gf_PI;
	m_fixedHudTransform.SetRotationXYZ(angles, hmdTransform.GetTranslation());
	Vec3 dir = m_fixedHudTransform.GetColumn1();
	Vec3 pos = m_fixedHudTransform.GetTranslation() + 5 * dir;
	m_fixedHudTransform.SetTranslation(pos);

	return true;
}

extern XrPosef CrysisToOpenXR(const Matrix34& transform);
extern Matrix34 OpenXRToCrysis(const XrQuaternionf& a, const XrVector3f& b);

void VRManager::SetHudInFrontOfPlayer()
{
	if (!m_fixedPositionInitialized)
	{
		if (RecalibrateView())
			m_fixedPositionInitialized = true;
	}

	gXR->SetHudPose(CrysisToOpenXR(m_fixedHudTransform));

	Vec2i renderSize = GetRenderSize();
	gXR->SetHudSize(4.f, 4.f * renderSize.y / renderSize.x);
}

void VRManager::SetHudAttachedToHead(float distance)
{
	m_fixedPositionInitialized = false;

	Matrix34 hudTransform = Matrix34(gXR->GetHmdTransform());
	Vec3 pos = hudTransform.GetTranslation();
	Ang3 angles;
	angles.SetAnglesXYZ((Matrix33)hudTransform);
	hudTransform.SetRotationXYZ(angles, pos);
	Vec3 forward = hudTransform.GetColumn1();
	hudTransform.SetTranslation(hudTransform.GetTranslation() + distance * forward);
	gXR->SetHudPose(CrysisToOpenXR(hudTransform));

	Vec2i renderSize = GetRenderSize();
	gXR->SetHudSize(distance, distance * renderSize.y / renderSize.x);
}

void VRManager::SetHudAttachedToOffHand()
{
	float vr_binocular_size = 0.8f;
	m_fixedPositionInitialized = false;
	bool leftHanded = g_pGameCVars->vr_weapon_hand == 0;
	Matrix34 transform = gXR->GetInput()->GetControllerTransform(leftHanded ? 1 : 0);

	Vec3 pos = transform.GetTranslation();
	Ang3 angles;
	angles.SetAnglesXYZ((Matrix33)transform);
	transform.SetRotationXYZ(angles, pos);

	Vec3 forward = transform.GetColumn1();
	transform.SetTranslation(transform.GetTranslation() + 0.5f * forward);
	transform = transform * Matrix34::CreateTranslationMat(Vec3((leftHanded ? -1 : 1) * vr_binocular_size / 2, 0, vr_binocular_size / 2));

	XrPosef hudTransform = CrysisToOpenXR(transform);
	gXR->SetHudPose(hudTransform);

	Vec2i renderSize = GetRenderSize();
	gXR->SetHudSize(vr_binocular_size, vr_binocular_size * renderSize.y / renderSize.x);
}

void VRManager::SetHudAttachedToWeaponHand()
{
	float vr_scope_size = 0.25f;
	m_fixedPositionInitialized = false;
	Matrix34 transform = gXR->GetInput()->GetControllerTransform(GetHandSide(WEAPON_HAND));
	Vec3 headPos = gXR->GetHmdTransform().GetTranslation() - Vec3(0, 0, vr_scope_size/2);
	Vec3 fwd = transform.GetTranslation() - headPos;
	Vec3 up = Vec3(0, 0, 1);
	Vec3 right = fwd.Cross(up).GetNormalized();
	up = right.Cross(fwd).GetNormalized();

	transform.SetFromVectors(right, fwd, up, transform.GetTranslation());
	Ang3 angles = Ang3::GetAnglesXYZ((Matrix33)transform);
	angles.y = 0;
	transform.SetRotationXYZ(angles, transform.GetTranslation());
	transform = transform * Matrix34::CreateTranslationMat(Vec3(0, 0.1f, vr_scope_size / 2));

	angles.SetAnglesXYZ((Matrix33)transform);
	Vec3 pos = transform.GetTranslation();
	transform.SetRotationXYZ(angles, pos);

	XrPosef hudTransform = CrysisToOpenXR(transform);
	gXR->SetHudPose(hudTransform);

	Vec2i renderSize = GetRenderSize();
	gXR->SetHudSize(vr_scope_size, vr_scope_size * renderSize.y / renderSize.x);
}

void VRManager::SetVehicleHud()
{
	m_fixedPositionInitialized = false;

	CPlayer* player = GetLocalPlayer();
	if (!player)
	{
		SetHudAttachedToHead();
		return;
	}

	float hudSize = 12.f;

	SMovementState state;
	player->GetMovementController()->GetMovementState(state);
	Vec3 crosshairPos = state.weaponPosition;
	Vec3 dir = state.aimDirection;
	crosshairPos += 20.f * dir;
	if (player->IsThirdPerson())
	{
		crosshairPos += 15.f * dir;
		hudSize = 20.f;
	}

	Matrix34 hudTransform = Matrix33::CreateRotationVDir(dir);
	hudTransform.SetTranslation(crosshairPos);
	hudTransform = GetBaseVRTransform(true).GetInvertedFast() * hudTransform;

	Matrix34 refTransform = GetReferenceTransform().GetInverted();
	refTransform.SetTranslation(GetHmdOffset());

	gXR->SetHudPose(CrysisToOpenXR(refTransform * hudTransform));
	Vec2i renderSize = GetRenderSize();
	gXR->SetHudSize(hudSize, hudSize * renderSize.y / renderSize.x);
}

void TwoBoneIKSolve(QuatT& a, QuatT& b, QuatT& c, const Vec3& t)
{
	QuatT wa = a;
	QuatT wb = wa * b;
	QuatT wc = wb * c;

	Vec3 a2b = wb.t - wa.t;
	Vec3 a2c = wc.t - wa.t;
	Vec3 b2c = wc.t - wb.t;
	Vec3 a2t = t - wa.t;

	float lab = a2b.GetLength();
	float lbc = b2c.GetLength();
	float lac = a2c.GetLength();
	float lat = clamp(a2t.GetLength(), 0, lab + lbc);

	// get current interior angles
	float ac_ab_0 = cry_acosf(a2c.Dot(a2b) / lab / lac);
	float ba_bc_0 = cry_acosf((-a2b).Dot(b2c) / lab / lbc);
	float ac_at_0 = cry_acosf(a2c.Dot(a2t) / lac / a2t.GetLength());

	// desired angles based on the cosine rule
	float ac_ab_1 = cry_acosf((lab*lab + lat*lat - lbc*lbc) / (2*lab*lat));
	float ba_bc_1 = cry_acosf((lab*lab + lbc*lbc - lat*lat) / (2*lab*lbc));

	// apply angles locally to the joints
	Vec3 axis0 = a2c.Cross(a2b).GetNormalized();
	Vec3 axis1 = a2c.Cross(a2t).GetNormalized();
	Quat r0 = Quat::CreateRotationAA(ac_ab_1 - ac_ab_0, wa.q.GetInverted() * axis0);
	Quat r1 = Quat::CreateRotationAA(ba_bc_1 - ba_bc_0, wb.q.GetInverted() * axis0);
	Quat r2 = Quat::CreateRotationAA(ac_at_0, wa.q.GetInverted() * axis1);
	a.q = a.q * (r0 * r2);
	b.q = b.q * r1;
}

void VRManager::SampleRightPistolSupportPose()
{
	if (!m_rightPistolSupportCharacter)
		m_rightPistolSupportCharacter = gEnv->pCharacterManager->CreateInstance("objects/weapons/us/socom/socom_right_fp.chr");
	if (!m_rightPistolSupportCharacter)
		return;

	const char* idle = "idle_right_01";
	IAnimationSet* animations = m_rightPistolSupportCharacter->GetIAnimationSet();
	ISkeletonAnim* animation = m_rightPistolSupportCharacter->GetISkeletonAnim();
	ISkeletonPose* pose = m_rightPistolSupportCharacter->GetISkeletonPose();
	const int id = animations ? animations->GetAnimIDByName(idle) : -1;
	if (!animation || !pose || id < 0)
		return;

	if (animation->GetNumAnimsInFIFO(0) == 0)
	{
		CryCharAnimationParams params(0, CA_MANUAL_UPDATE | CA_FORCE_SKELETON_UPDATE);
		params.m_fTransTime = 0.f;
		if (!animation->StartAnimation(idle, nullptr, nullptr, nullptr, params) || animation->GetNumAnimsInFIFO(0) == 0)
			return;
	}
	const bool loaded = (animations->GetAnimationFlags(id) & CA_ASSET_LOADED) != 0;
	animation->GetAnimFromFIFO(0, 0).m_fAnimTime = 0.5f;
	const QuatT location(IDENTITY);
	pose->SetForceSkeletonUpdate(7);
	m_rightPistolSupportCharacter->SkeletonPreProcess(location, location, gVRRenderer->GetCurrentViewCamera(), 0x55);
	m_rightPistolSupportCharacter->SkeletonPostProcess(location, location, nullptr, 0.f, 0x55);
	m_rightPistolSupportReady = loaded;
}

ISkeletonPose* VRManager::GetRightPistolSupportPose() const
{
	return m_rightPistolSupportReady ? m_rightPistolSupportCharacter->GetISkeletonPose() : nullptr;
}

void VRManager::CalcWeaponArmIK(int side, ISkeletonPose* skeleton, CWeapon* weapon)
{
	// the way this works is that the weapon and thus the hands are already positioned as intended
	// we merely set a new base position for the shoulder joint and then IK solve such that the hand joint
	// ends up in its previous position

	int16 shoulderJointId = skeleton->GetJointIDByName(side == 1 ? "upperarm_R" : "upperarm_L");
	int16 elbowJointId = skeleton->GetJointIDByName(side == 1 ? "forearm_R" : "forearm_L");
	int16 handJointId = skeleton->GetJointIDByName(side == 1 ? "hand_R" : "hand_L");

	const bool mounted = MountedGunId() == weapon->GetEntityId();
	if (mounted && (shoulderJointId < 0 || elbowJointId < 0 || handJointId < 0))
		return;
	const Matrix34 weaponTM = mounted ? weapon->GetEntity()->GetSlotWorldTM(CItem::eIGS_FirstPerson)
		: weapon->GetEntity()->GetWorldTM();
	QuatT shoulderJoint = mounted ? skeleton->GetDefaultAbsJointByID(shoulderJointId)
		: skeleton->GetAbsJointByID(shoulderJointId);
	QuatT elbowJoint = skeleton->GetDefaultRelJointByID(elbowJointId);
	QuatT handJoint = skeleton->GetDefaultRelJointByID(handJointId);
	QuatT target = skeleton->GetAbsJointByID(handJointId);

	bool isMainHand = side == g_pGameCVars->vr_weapon_hand;
	bool offHandOnly = IsWeaponHeldOnlyByOffHand(weapon->GetEntityId());
	bool offHandFollowsGun = m_offHandWeapon == weapon->GetEntityId() || weapon->IsDualWield() || weapon->IsMounted();
	bool isFists = weapon->GetEntity()->GetClass() == CItem::sFistsClass;
	bool isOffHandClass = weapon->GetEntity()->GetClass() == CItem::sOffHandClass;
	const int pistolHand = UsesIndependentPistolGrip(*weapon) ? GetPistolHand(weapon->GetEntityId()) : -1;
	if (pistolHand >= 0)
	{
		isMainHand = side == pistolHand;
		offHandFollowsGun = m_offHandWeapon == weapon->GetEntityId();
	}
	const bool pointing = IsWeaponMenuModel(weapon->GetEntityId()) && side == m_weaponMenu.pointer;
	const bool handDetached = mounted ? !HasMountedGrip(side)
		: pointing || IsHoldingGrenade(side) || (isMainHand ? offHandOnly : !offHandFollowsGun);
	QuatT reloadWrist;
	const bool reloading = !mounted && GetManualReloadWrist(*weapon, side, reloadWrist);
	QuatT dialWrist;
	const bool dialing = !mounted && !reloading && !pointing && handDetached && !IsHoldingGrenade(side)
		&& GetScopeDialWrist(*weapon, side, dialWrist);
	if (mounted || reloading || pointing || dialing || !handDetached)
		m_handContact[side].weapon = 0;
	if (mounted)
	{
		// Only the held wrist and fingers come from the gun animation.
		if (handDetached)
			target = weapon->CalcHandFromControllerInWeapon(side, weaponTM.GetInvertedFast() * GetWorldControllerWeaponTransform(side));
		// Seed the elbow bend in the seat frame, independent of gun elevation.
		shoulderJoint.q = Quat(weaponTM).GetInverted() * Quat(m_mountedGun.view) * shoulderJoint.q;
	}
	else if (reloading)
	{
		shoulderJoint.q = reloadWrist.q * target.q.GetInverted() * shoulderJoint.q;
		target = reloadWrist;
	}
	else if (handDetached || isOffHandClass)
	{
		// Only change the free palm's IK target. The tracked grip and aim are independent
		// of this correction, and the reload and support poses own their contact points.
		Quat origHandRot = target.q;
		Matrix34 palm = weaponTM.GetInvertedFast() * GetWorldControllerWeaponTransform(side);
		if (!pointing && !dialing)
			palm.SetTranslation(ResolvePalmContact(*weapon, side, palm.GetTranslation(), true));
		target = weapon->CalcHandFromControllerInWeapon(side, palm);
		if (dialing)
			target = QuatT::CreateNLerp(target, dialWrist, m_scopeDial.blend);
		Quat rotDiff = target.q * origHandRot.GetInverted();
		shoulderJoint.q = rotDiff * shoulderJoint.q;
	}
	else if (pistolHand < 0 && weapon->UsesVRManualReload() && g_pGameCVars->vr_weapon_hand == 0)
	{
		// The rifle has one first-person rig. Place the opposite wrist at its stock contact point.
		const int source = skeleton->GetJointIDByName(side == 0 ? "hand_R" : "hand_L");
		const int sourceTerm = skeleton->GetJointIDByName(side == 0 ? "hand_R_term" : "hand_L_term");
		const int targetTerm = skeleton->GetJointIDByName(side == 0 ? "hand_L_term" : "hand_R_term");
		if (source >= 0 && sourceTerm >= 0 && targetTerm >= 0)
		{
			const Quat before = target.q;
			const Quat delta = skeleton->GetAbsJointByID(source).q * skeleton->GetDefaultAbsJointByID(source).q.GetInverted();
			target.q = Quat(delta.w, delta.v.x, -delta.v.y, -delta.v.z) * skeleton->GetDefaultAbsJointByID(handJointId).q;
			const Vec3 contact = side == 0 ? skeleton->GetAbsJointByID(sourceTerm).t : weapon->GetLocalOffHandGrabPosition();
			target.t = contact - target.q * skeleton->GetRelJointByID(targetTerm).t;
			shoulderJoint.q = target.q * before.GetInverted() * shoulderJoint.q;
		}
	}
	else if (pistolHand == 0 && side == 1 && weapon->GetStats().hand == CItem::eIH_Left && !weapon->IsReloading())
	{
		if (ISkeletonPose* source = GetRightPistolSupportPose())
		{
			const Quat originalRotation = target.q;
			Vec3 grabPoint;
			if (GetMirroredPistolSupport(*source, *skeleton, target, grabPoint))
			{
				shoulderJoint.q = target.q * originalRotation.GetInverted() * shoulderJoint.q;
				ApplyMirroredHandFingers(0, *source, *skeleton);
			}
		}
	}

	// if actual hand is too far from the estimated shoulder position, we need to move the whole arm forward
	float maxDistance = 0.99f * (elbowJoint.t.GetLength() + handJoint.t.GetLength());
	// also require a min distance / angle of > 90° at the elbow, since otherwise the IK can look really off
	// better to just move back the whole arm then
	float minDistance = 0.8f * cry_sqrtf_fast(elbowJoint.t.GetLengthSquared() + handJoint.t.GetLengthSquared());

	Vec3 shoulderWorldPos = gVR->EstimateShoulderPosition(side, weaponTM.TransformPoint(target.t), minDistance, maxDistance);
	Matrix34 invEntityTrans = weaponTM.GetInvertedFast();
	Vec3 shoulderInWeaponPos = invEntityTrans.TransformPoint(shoulderWorldPos);
	shoulderJoint.t = shoulderInWeaponPos;

	TwoBoneIKSolve(shoulderJoint, elbowJoint, handJoint, target.t);

	// make sure the hand joint really ends up in the same position and orientation, no matter what
	handJoint.q = (shoulderJoint.q * elbowJoint.q).GetInverted() * target.q;
	Vec3 diffToTarget = target.t - (shoulderJoint * elbowJoint * handJoint).t;
	shoulderJoint.t += diffToTarget;

	int16 parent = skeleton->GetParentIDByID(shoulderJointId);
	shoulderJoint = skeleton->GetAbsJointByID(parent).GetInverted() * shoulderJoint;
	skeleton->SetPostProcessQuat(shoulderJointId, shoulderJoint);
	skeleton->SetPostProcessQuat(elbowJointId, elbowJoint);
	skeleton->SetPostProcessQuat(handJointId, handJoint);

	if (mounted)
	{
		if (handDetached)
			ApplyHandPose(side, skeleton, gXR->GetInput()->GetGripAmount(side));
		return;
	}

	if (pointing)
	{
		ApplyPointingPose(side, *skeleton);
		return;
	}
	if (dialing)
	{
		// The trigger operates the dial. Only squeeze should close the free hand.
		ApplyPinchPose(side, *skeleton, m_scopeDial.blend, gXR->GetInput()->GetSqueezeAmount(side));
		return;
	}
	if (ApplyManualReloadFingers(*weapon, side, *skeleton))
		return;
	if (pistolHand < 0 && !handDetached && weapon->UsesVRManualReload() && g_pGameCVars->vr_weapon_hand == 0)
		ApplyMirroredHandFingers(1 - side, *skeleton, *skeleton);

	const bool holdingGrenade = IsHoldingGrenade(side);
	if (holdingGrenade || (m_grenadeReleaseHand == side && !IsHandHoldingWeapon(side)))
	{
		ISkeletonPose* gripPose = m_grenadeGripCharacter ? m_grenadeGripCharacter->GetISkeletonPose() : nullptr;
		if (!gripPose || !ApplyVanillaGrenadeGrip(side, skeleton, gripPose))
			ApplyHandPose(side, skeleton, holdingGrenade ? 0.75f : 0.f);
		return;
	}

	if ((handDetached || isFists || isOffHandClass) && (side != 0 || !isOffHandClass))
	{
		const float grip = isFists ? GetFistGripAmount(side) : gXR->GetInput()->GetGripAmount(side);
		ApplyHandPose(side, skeleton, grip);
	}
}

VRManager::WeaponSlot VRManager::GetWeaponSlot()
{
	if (!gXR->GetInput()->HasControllerPose(GetHandSide(WEAPON_HAND)))
		return WeaponSlot::None;
	if (IsHandNearShoulder(WEAPON_HAND))
		return WeaponSlot::Shoulder;
	if (IsHandNearHip(WEAPON_HAND))
		return WeaponSlot::Hip;
	if (IsHandBehindBack(WEAPON_HAND) || IsHandNearChest(WEAPON_HAND))
		return WeaponSlot::Explosives;
	return WeaponSlot::None;
}

VRManager::WeaponSlot VRManager::GetWeaponSlot(const CWeapon& weapon) const
{
	IEntityClass* itemClass = weapon.GetEntity()->GetClass();
	if (itemClass == CItem::sFistsClass || itemClass == CItem::sOffHandClass || itemClass == CItem::sBinocularsClass)
		return WeaponSlot::None;
	if (itemClass == CItem::sC4Class || itemClass == CItem::sRocketLauncherClass || itemClass == CItem::sDetonatorClass)
		return WeaponSlot::Explosives;

	IItemSystem* items = g_pGame->GetIGameFramework()->GetIItemSystem();
	const char* category = items->GetItemCategory(itemClass->GetName());
	if (category && strcmp(category, "medium") == 0)
		return WeaponSlot::Shoulder;
	if (category && strcmp(category, "small") == 0)
		return WeaponSlot::Hip;
	if (category && strcmp(category, "explosive") == 0)
		return WeaponSlot::Explosives;
	return WeaponSlot::None;
}

void VRManager::SelectSlotWeapon(CPlayer& player, WeaponSlot slot, bool cycle)
{
	if (slot == WeaponSlot::None)
		return;

	IInventory* inventory = player.GetInventory();
	int count = inventory->GetCount();
	EntityId& remembered = m_slotItems[static_cast<int>(slot)];
	// The detonator is another mode of the C4 slot entry, so the inventory cursor stays on C4.
	int start = remembered ? inventory->FindItem(remembered) : -1;
	if (!cycle && start >= 0)
		start = (start + count - 1) % count;

	for (int i = 1; i <= count; ++i)
	{
		EntityId itemId = inventory->GetItem((start + i) % count);
		if (cycle && itemId == remembered)
			return;
		CWeapon* weapon = player.GetWeapon(itemId);
		if (!weapon || !weapon->CanSelect() || weapon->IsMounted() || weapon->IsDualWieldSlave() || UsesIndependentPistolGrip(*weapon)
			|| weapon->GetEntity()->GetClass() == CItem::sDetonatorClass || GetWeaponSlot(*weapon) != slot)
			continue;

		DetachOffHandFromWeapon();
		player.SelectItem(itemId, true);
		EntityId selectedId = player.GetCurrentItemId();
		if (selectedId == itemId || (weapon->GetEntity()->GetClass() == CItem::sC4Class
			&& selectedId && selectedId == inventory->GetItemByClass(CItem::sDetonatorClass)))
		{
			remembered = itemId;
			m_grippedWeapon = selectedId;
			return;
		}
	}
}

void VRManager::SerializeWeaponSlots(TSerialize ser, EntityId playerId)
{
	if (ser.IsReading())
	{
		ResetWeaponGrip();
	}
	if (ser.IsReading() || m_slotPlayer != playerId)
		std::fill(std::begin(m_slotItems), std::end(m_slotItems), EntityId(0));
	m_slotPlayer = playerId;
	if (ser.BeginOptionalGroup("VRWeaponSlots", true))
	{
		ser.Value("shoulder", m_slotItems[static_cast<int>(WeaponSlot::Shoulder)], 'eid');
		ser.Value("hip", m_slotItems[static_cast<int>(WeaponSlot::Hip)], 'eid');
		ser.Value("explosives", m_slotItems[static_cast<int>(WeaponSlot::Explosives)], 'eid');
		ser.EndGroup();
	}
}

bool VRManager::CanCycleWeaponSlot()
{
	CPlayer* player = GetLocalPlayer();
	if (!player || !IsMainHandGrippingWeapon() || m_grippedWeapon != player->GetCurrentItemId())
		return false;

	CWeapon* weapon = player->GetWeapon(m_grippedWeapon);
	WeaponSlot handSlot = GetWeaponSlot();
	return weapon && handSlot != WeaponSlot::None && handSlot == GetWeaponSlot(*weapon);
}

void VRManager::CycleWeaponSlot()
{
	if (CanCycleWeaponSlot())
		SelectSlotWeapon(*GetLocalPlayer(), GetWeaponSlot(), true);
}

float VRManager::GetFistGripAmount(int side)
{
	if (side == GetHandSide(WEAPON_HAND) && GetWeaponSlot() != WeaponSlot::None)
		return 0.f;
	return gXR->GetInput()->GetSqueezeAmount(side);
}

Matrix34 VRManager::GetOffHandWeaponTransform(CWeapon& weapon, bool record)
{
	const int pistolSupportHand = GetPistolSupportHand();
	const int hand = pistolSupportHand >= 0 ? pistolSupportHand : GetHandSide(OFF_HAND);
	Matrix34 pose = GetBaseVRTransform(true) * GetWeaponGripInPlayer(weapon, hand) * m_offHandToWeapon;
	pose.AddTranslation(WeaponCollisionOffset(weapon, pose, record));
	return pose;
}

static void SetTwoHandStability(CWeapon& weapon, bool enabled)
{
	IFireMode* fireMode = weapon.GetFireMode(weapon.GetCurrentFireMode());
	if (!fireMode)
		return;
	if (enabled)
	{
		if (IZoomMode* zoomMode = weapon.GetZoomMode(0))
			zoomMode->ApplyZoomMod(fireMode);
	}
	else
	{
		fireMode->ResetRecoilMod();
		fireMode->ResetSpreadMod();
	}
}

bool VRManager::UsesIndependentPistolGrip(const CItem& item) const
{
	const CActor* owner = item.GetOwnerActor();
	return !gEnv->bMultiplayer && item.GetEntity()->GetClass() == CItem::sSOCOMClass
		&& owner && owner->IsClient();
}

int VRManager::GetPistolHand(EntityId itemId) const
{
	return m_weaponEquipment.GetHand(GetLocalPlayer(), itemId);
}

bool VRManager::IsPistolEquipped(EntityId itemId) const
{
	return m_weaponEquipment.IsEquipped(GetLocalPlayer(), itemId);
}

int VRManager::GetPistolSupportHand() const
{
	const int pistolHand = GetPistolHand(m_offHandWeapon);
	return pistolHand >= 0 ? 1 - pistolHand : -1;
}

CWeapon* VRManager::GetHeldPistol(int side) const
{
	return m_weaponEquipment.GetHeldWeapon(GetLocalPlayer(), side);
}

void VRManager::StowPistol(CPlayer* player, int side)
{
	const EntityId itemId = m_weaponEquipment.GetWeapon(side);
	for (auto& contact : m_weaponContact)
		if (contact.id == itemId)
			contact = WeaponContact{};
	if (itemId && itemId == m_offHandWeapon)
		DetachOffHandFromWeapon();
	CWeapon* weapon = player && itemId ? player->GetWeapon(itemId) : nullptr;
	if (weapon && weapon->GetOwnerId() != player->GetEntityId())
		weapon = nullptr;
	m_pistolDrops[side] = MagazineDrop{};
	if (itemId && m_manualReload.weapon == itemId)
		CancelManualReload();
	m_weaponEquipment.Unequip(side, weapon);
	if (weapon && weapon->GetOwnerId() == player->GetEntityId())
		weapon->StopVRPistolFire();
}

bool VRManager::UpdatePistolSupportGrip(CWeapon& pistol, int side, const bool (&down)[2], const bool (&pressed)[2])
{
	if (pistol.GetEntityId() != m_offHandWeapon)
		return down[side];

	const int supportHand = 1 - side;
	if (!down[supportHand])
	{
		const bool primaryStillHolding = down[side] && !m_mainHandReleased;
		DetachOffHandFromWeapon();
		return primaryStillHolding;
	}

	if (!down[side] && !m_mainHandReleased)
	{
		const Matrix34 supportGrip = GetWorldControllerWeaponTransform(supportHand);
		m_offHandToWeapon = supportGrip.GetInvertedFast() * pistol.GetEntity()->GetWorldTM();
		m_offHandToWeapon.SetTranslation(-m_offHandToWeapon.TransformVector(pistol.GetLocalOffHandGrabPosition()));
		m_mainHandReleased = true;
		pistol.StopVRPistolFire();
		SetTwoHandStability(pistol, false);
	}
	else if (m_mainHandReleased && pressed[side])
	{
		const Matrix34 primaryGrip = GetOffHandWeaponTransform(pistol) * pistol.GetInverseGripTransform().GetInvertedFast();
		const Vec3 handPosition = GetWorldControllerWeaponTransform(side).GetTranslation();
		if (handPosition.GetDistance(primaryGrip.GetTranslation()) <= 0.18f)
		{
			m_mainHandReleased = false;
			SetTwoHandStability(pistol, true);
		}
	}
	return true;
}

bool VRManager::UpdatePistolGrips(CPlayer& player, const bool (&down)[2], const bool (&pressed)[2])
{
	const EntityId currentId = player.GetCurrentItemId();
	CWeapon* current = player.GetWeapon(currentId);
	CWeapon* pistol = current && UsesIndependentPistolGrip(*current) ? current : nullptr;
	EntityId slaveId = pistol ? pistol->GetDualWieldSlaveId() : 0;
	for (int side = 0; side < 2; ++side)
	{
		if (!m_weaponEquipment.GetWeapon(side))
			continue;
		CWeapon* held = GetHeldPistol(side);
		if (!held || !UpdatePistolSupportGrip(*held, side, down, pressed))
			StowPistol(&player, side);
	}

	if (m_grippedWeapon || (currentId && (!current || (GetWeaponSlot(*current) == WeaponSlot::None
		&& current->GetEntity()->GetClass() != CItem::sFistsClass))))
		return false;

	CWeapon* offHandItem = player.GetWeaponByClass(CItem::sOffHandClass);
	if ((!current || (!current->IsMounted() && !current->IsModifying())) && (!offHandItem || !offHandItem->IsSelected()))
	{
		for (int side = 0; side < 2; ++side)
		{
			if (!pressed[side] || m_weaponEquipment.GetWeapon(side) || side == GetPistolSupportHand())
				continue;
			if (!IsHandNearHip(side == 0 ? LEFT_HAND : RIGHT_HAND))
			{
				if (!m_offHandWeapon)
					if (CWeapon* held = GetHeldPistol(1 - side))
						TryGrabWeaponWithOffHand(*held, side);
				continue;
			}
			if (!pistol)
			{
				CWeapon* candidate = player.GetWeaponByClass(CItem::sSOCOMClass);
				if (candidate && candidate->IsDualWieldSlave())
					candidate = player.GetWeapon(candidate->GetDualWieldMasterId());
				if (!candidate || !candidate->CanSelect())
					continue;
				player.SelectItem(candidate->GetEntityId(), true);
				if (player.GetCurrentItemId() != candidate->GetEntityId())
					continue;
				pistol = candidate;
				slaveId = pistol->GetDualWieldSlaveId();
			}

			// The native pair uses the left-hand model for the second pistol.
			EntityId itemId = side == 0 && slaveId ? slaveId : pistol->GetEntityId();
			if (itemId == m_weaponEquipment.GetWeapon(1 - side))
				itemId = itemId == slaveId ? pistol->GetEntityId() : slaveId;
			if (CWeapon* selected = player.GetWeapon(itemId))
				m_weaponEquipment.Equip(side, *selected);
		}

	}
	return m_weaponEquipment.HasWeapon();
}

void VRManager::UpdateWeaponGrip(CPlayer* player, bool mainGripDown, bool offGripDown, bool mainGripPressed, bool offGripPressed)
{
	if (!player || !player->GetInventory() || !player->CanUseVRWeaponSlots())
	{
		ResetWeaponGrip();
		return;
	}

	if (m_slotPlayer != player->GetEntityId())
	{
		ResetWeaponGrip();
		m_slotPlayer = player->GetEntityId();
		std::fill(std::begin(m_slotItems), std::end(m_slotItems), EntityId(0));
	}

	const bool leftIsMain = GetHandSide(WEAPON_HAND) == 0;
	const bool gripDown[2] = {leftIsMain ? mainGripDown : offGripDown, leftIsMain ? offGripDown : mainGripDown};
	const bool gripPressed[2] = {leftIsMain ? mainGripPressed : offGripPressed, leftIsMain ? offGripPressed : mainGripPressed};
	if (!gEnv->bMultiplayer && UpdatePistolGrips(*player, gripDown, gripPressed))
		return;

	EntityId currentId = player->GetCurrentItemId();
	CWeapon* weapon = player->GetWeapon(currentId);
	if (m_grippedWeapon && m_grippedWeapon != currentId)
	{
		// The native reload action can trade C4 for its detonator and back.
		CWeapon* previous = player->GetWeapon(m_grippedWeapon);
		IEntityClass* oldClass = previous ? previous->GetEntity()->GetClass() : nullptr;
		IEntityClass* newClass = weapon ? weapon->GetEntity()->GetClass() : nullptr;
		if (IsMainHandGrippingWeapon() && ((oldClass == CItem::sC4Class && newClass == CItem::sDetonatorClass)
			|| (oldClass == CItem::sDetonatorClass && newClass == CItem::sC4Class)))
		{
			DetachOffHandFromWeapon();
			m_grippedWeapon = currentId;
		}
		else
		{
			ResetWeaponGrip();
		}
	}

	bool wasOffHandOnly = IsWeaponHeldOnlyByOffHand(currentId);
	if (!offGripDown)
		DetachOffHandFromWeapon();
	else if (offGripPressed && IsMainHandGrippingWeapon())
		TryGrabWeaponWithOffHand();

	if (weapon && wasOffHandOnly && offGripDown && mainGripPressed)
	{
		Matrix34 gripInWorld = GetOffHandWeaponTransform(*weapon) * weapon->GetInverseGripTransform().GetInvertedFast();
		Vec3 handPosition = GetWorldControllerWeaponTransform(GetHandSide(WEAPON_HAND)).GetTranslation();
		if (handPosition.GetDistance(gripInWorld.GetTranslation()) <= 0.18f)
		{
			m_mainHandReleased = false;
			SetTwoHandStability(*weapon, true);
		}
	}
	else if (weapon && IsMainHandGrippingWeapon() && !mainGripDown)
	{
		if (m_offHandWeapon == currentId)
		{
			Matrix34 offHand = GetWorldControllerWeaponTransform(GetHandSide(OFF_HAND));
			m_offHandToWeapon = offHand.GetInvertedFast() * weapon->GetEntity()->GetWorldTM();
			m_offHandToWeapon.SetTranslation(-m_offHandToWeapon.TransformVector(weapon->GetLocalOffHandGrabPosition()));
			m_mainHandReleased = true;
			weapon->OnAction(player->GetEntityId(), g_pGameActions->attack1, eAAM_OnRelease, 0.f);
			weapon->ExitZoom();
			SetTwoHandStability(*weapon, false);
		}
		else
		{
			ResetWeaponGrip();
		}
	}

	CWeapon* offHandItem = player->GetWeaponByClass(CItem::sOffHandClass);
	if (m_grippedWeapon
		|| (weapon && (weapon->IsMounted() || weapon->IsModifying())))
		return;

	EntityId fistsId = player->GetInventory()->GetItemByClass(CItem::sFistsClass);
	// Binoculars and other items selected by the game can keep their own controls.
	if (currentId && currentId != fistsId && (!weapon || GetWeaponSlot(*weapon) == WeaponSlot::None))
		return;
	if (mainGripPressed && !wasOffHandOnly && (!offHandItem || !offHandItem->IsSelected()))
		SelectSlotWeapon(*player, GetWeaponSlot(), false);
	if (!m_grippedWeapon && fistsId && player->GetCurrentItemId() != fistsId)
		player->SelectItem(fistsId, false);
}

void VRManager::ResetWeaponGrip()
{
	m_weaponInertia.valid = false;
	for (auto& contact : m_weaponContact)
		contact = WeaponContact{};
	if (IsWeaponMenuActive())
	{
		CPlayer* player = GetLocalPlayer();
		if (CWeapon* weapon = player ? player->GetWeapon(m_weaponMenu.weapon) : nullptr)
			weapon->ResetAccessoriesScreen(player);
		if (IsWeaponMenuActive())
			EndWeaponAccessories();
	}
	CancelManualReload();
	ReleaseScopeDial();
	if (m_weaponEquipment.HasWeapon())
	{
		CPlayer* player = GetLocalPlayer();
		for (int side = 0; side < 2; ++side)
			StowPistol(player, side);
	}
	DetachOffHandFromWeapon();
	m_grippedWeapon = 0;
}

bool VRManager::IsOffHandGrabbingWeapon() const
{
	CPlayer* player = GetLocalPlayer();
	return player && m_offHandWeapon
		&& (m_offHandWeapon == player->GetCurrentItemId() || GetPistolSupportHand() >= 0);
}

void VRManager::TryGrabWeaponWithOffHand()
{
	CPlayer* player = GetLocalPlayer();
	CWeapon* weapon = player ? player->GetWeapon(player->GetCurrentItemId()) : nullptr;
	if (!weapon || weapon->GetEntityId() != m_grippedWeapon || weapon->IsDualWield() || weapon->IsMounted())
		return;

	TryGrabWeaponWithOffHand(*weapon, GetHandSide(OFF_HAND));
}

void VRManager::TryGrabWeaponWithOffHand(CWeapon& weapon, int side)
{
	const Vec3 controllerPos = GetWorldControllerWeaponTransform(side).GetTranslation();
	const Vec3 grabPosition = weapon.GetEntity()->GetWorldTM().TransformPoint(weapon.GetLocalOffHandGrabPosition());
	if (grabPosition.GetDistance(controllerPos) <= 0.3f)
	{
		m_offHandWeapon = weapon.GetEntityId();
		SetTwoHandStability(weapon, true);
	}
}

void VRManager::DetachOffHandFromWeapon()
{
	if (!m_offHandWeapon)
		return;

	ResetWeaponStabilization();
	CPlayer* player = GetLocalPlayer();
	CWeapon* weapon = player ? player->GetWeapon(m_offHandWeapon) : nullptr;
	if (weapon && weapon->GetOwnerId() == player->GetEntityId())
		SetTwoHandStability(*weapon, false);
	m_offHandWeapon = 0;
	if (m_mainHandReleased)
		m_grippedWeapon = 0;
	m_mainHandReleased = false;
}

// Standalone VR props do not receive CItem::CloakSync. Match the suit
// immediately, including when a hidden model comes back into use mid-cloak.
// A released prop no longer has an owner. Leave other material layers alone.
void VRManager::SyncEquipmentCloak(IEntity& model, CPlayer* owner)
{
	auto* target = static_cast<IEntityRenderProxy*>(model.GetProxy(ENTITY_PROXY_RENDER));
	if (!target)
		return;
	auto* source = owner ? static_cast<IEntityRenderProxy*>(owner->GetEntity()->GetProxy(ENTITY_PROXY_RENDER)) : nullptr;
	const bool cloaked = source && (source->GetMaterialLayersMask() & MTL_LAYER_CLOAK);
	const uint8 mask = target->GetMaterialLayersMask();
	const uint32 blend = target->GetMaterialLayersBlend();
	const uint8 nextMask = cloaked ? mask | MTL_LAYER_CLOAK : mask & ~MTL_LAYER_CLOAK;
	const uint32 nextBlend = cloaked ? blend | MTL_LAYER_BLEND_CLOAK : blend & ~MTL_LAYER_BLEND_CLOAK;
	if (nextMask != mask)
		target->SetMaterialLayersMask(nextMask);
	if (nextBlend != blend)
		target->SetMaterialLayersBlend(nextBlend);
}

CPlayer* VRManager::GetLocalPlayer() const
{
	return static_cast<CPlayer *>(gEnv->pGame->GetIGameFramework()->GetClientActor());
}

int VRManager::GetHandSide(EVRHand hand) const
{
	switch (hand)
	{
	case LEFT_HAND: return 0;
	case RIGHT_HAND: return 1;
	case WEAPON_HAND: return g_pGameCVars->vr_weapon_hand;
	case OFF_HAND: return 1 - g_pGameCVars->vr_weapon_hand;
	case MOVEMENT_HAND: return g_pGameCVars->vr_movement_hand;
	case ROTATION_HAND: return 1 - g_pGameCVars->vr_movement_hand;
	}

	return 0;
}

bool VRManager::IsHandNearHead(EVRHand hand, float maxDist)
{
	Vec3 headPosition = gXR->GetHmdTransform().GetTranslation();
	Vec3 handPosition = gXR->GetInput()->GetControllerTransform(GetHandSide(hand)).GetTranslation();

	return handPosition.GetDistance(headPosition) < maxDist;
}

bool VRManager::IsHandNearShoulder(EVRHand hand)
{
	int handSide = GetHandSide(hand);
	Vec3 handLocation = gXR->GetInput()->GetControllerTransform(handSide).GetTranslation();
	Matrix44 headTransform = gXR->GetHmdTransform();
	Vec3 headLocation = headTransform.GetTranslation();

	Ang3 headRot = Ang3::GetAnglesXYZ((Matrix33)headTransform);
	headRot.x = headRot.y = 0;
	Quat headQuat = Quat::CreateRotationXYZ(headRot);
	Vec3 headFwd = headQuat.GetColumn1();
	Vec3 headUp = headQuat.GetColumn2();
	Vec3 headRight = headQuat.GetColumn0();

	Vec3 fromHead = handLocation - headLocation;
	float fwd = fromHead.Dot(headFwd);
	float up = fromHead.Dot(headUp);
	float right = fromHead.Dot(headRight);

	if (fwd > .15f || up < -.15f)
	{
		return false;
	}

	if (handSide == 0)
		return right < 0;
	else
		return right > 0;
}

bool VRManager::IsHandNearHip(EVRHand hand)
{
	const int side = GetHandSide(hand);
	auto* input = gXR->GetInput();
	if (!input->HasControllerPose(side))
		return false;

	const Matrix34 handTransform = input->GetControllerTransform(side);
	const Vec3 handPosition = handTransform.GetTranslation();
	if (handPosition.z < 0.30f || handTransform.GetColumn1().z >= -0.7f)
		return false;

	const Matrix44 headTransform = gXR->GetHmdTransform();
	const Vec3 headPosition = headTransform.GetTranslation();
	const float yaw = Ang3(headTransform).z;
	const Vec3 handFromHead = Matrix33::CreateRotationZ(-yaw) * (handPosition - headPosition);
	const float grenadeDistance = clamp_tpl(g_pGameCVars->vr_inventory_distance, 0.05f, 0.50f);
	if (handFromHead.y > grenadeDistance)
		return false;

	// Match the belt height used by the grenade pickup, with one holster beside each hip.
	const float beltDrop = clamp_tpl(headPosition.z * 0.40f, 0.43f, 0.66f);
	const Vec3 holsterCenter(side == 0 ? -0.25f : 0.25f, -0.03f, -beltDrop);
	const Vec3 offset = handFromHead - holsterCenter;
	const Vec3 normalizedOffset(offset.x / 0.14f, offset.y / 0.13f, offset.z / 0.17f);
	return normalizedOffset.GetLengthSquared() <= 1.f;
}

bool VRManager::IsHandNearChest(EVRHand hand)
{
	int handSide = GetHandSide(hand);
	Matrix44 headTransform = gXR->GetHmdTransform();
	Matrix34 handTransform = gXR->GetInput()->GetControllerTransform(handSide);

	Ang3 headAngles = Ang3::GetAnglesXYZ((Matrix33)headTransform);
	headAngles.x = headAngles.y = 0;
	Matrix33 headRot(headAngles);

	// for chest, check that we are near the camera height, in front of the head and generally not too far away in 2D
	Vec3 handToHead = headTransform.GetTranslation() - handTransform.GetTranslation();
	handToHead.z = 0;
	float headHeight = headTransform.GetTranslation().z;
	float handHeight = handTransform.GetTranslation().z;
	return handHeight >= .75f * headHeight && handToHead.Dot(headRot.GetColumn(1)) < 0.f && fabsf(handTransform.GetColumn1().Dot(headRot.GetColumn0())) >= 0.7f && handToHead.GetLength2D() <= .2f;
}

const ray_hit* VRManager::GetPointAtPoint(float maxDist) const
{
	if (m_offHandRayHitAny)
	{
		if (maxDist > 0 && m_offHandRayHit.dist <= maxDist)
			return &m_offHandRayHit;
	}

	return nullptr;
}

bool VRManager::IsHandBehindBack(EVRHand hand)
{
	int handSide = GetHandSide(hand);
	Matrix44 headTransform = gXR->GetHmdTransform();
	Matrix34 handTransform = gXR->GetInput()->GetControllerTransform(handSide);

	Ang3 headAngles = Ang3::GetAnglesXYZ((Matrix33)headTransform);
	headAngles.x = headAngles.y = 0;
	Matrix33 headRot(headAngles);

	// for backwards, check that we are at least behind camera and that hand fwd is not pointing downwards
	Vec3 handToHead = headTransform.GetTranslation() - handTransform.GetTranslation();
	handToHead.z = 0;
	return handToHead.Dot(headRot.GetColumn(1)) > 0.f && handTransform.GetColumn1().Dot(Vec3(0, 0, -1)) <= 0.5f;
}

void VRManager::UpdateSmoothedPlayerHeight()
{
	//smooth out the view elevation
	CPlayer* player = GetLocalPlayer();
	if (!player)
		return;

	float playerHeight = player->GetEntity()->GetWorldPos().z;

	const SPlayerStats& stats = *static_cast<SPlayerStats*>(player->GetActorStats());
	if (stats.inAir < 0.1f && !stats.flyMode && !stats.spectatorMode)
	{
		if (m_smoothHeightType != 1)
		{
			m_smoothedHeight = playerHeight;
			m_smoothHeightType = 1;
		}

		Interpolate(m_smoothedHeight, playerHeight,15.0f,gEnv->pSystem->GetITimer()->GetFrameTime());
	}
	else
	{
		if (m_smoothHeightType == 1)
		{
			m_smoothedHeightOffset = m_smoothedHeight - playerHeight;
			m_smoothHeightType = 2;
		}

		Interpolate(m_smoothedHeightOffset,0.0f,15.0f,gEnv->pSystem->GetITimer()->GetFrameTime());
		m_smoothedHeight = playerHeight + m_smoothedHeightOffset;
	}
}

void VRManager::InitDevice(IDXGISwapChain* swapchain)
{
	m_hudTexture.Reset();
	m_eyeViews[0].Reset();
	m_eyeViews[1].Reset();
	m_eyeTextures[0].Reset();
	m_eyeTextures[1].Reset();

	CryLogAlways("Acquiring device...");
	swapchain->GetDevice(__uuidof(ID3D10Device1), (void**)m_device.ReleaseAndGetAddressOf());
	if (!m_device)
	{
		CryLogAlways("Failed to get game's D3D10.1 device!");
		return;
	}
	if (m_device->GetFeatureLevel() != D3D10_FEATURE_LEVEL_10_1)
	{
		CryLogAlways("Device only has feature level %i", m_device->GetFeatureLevel());
	}

	ComPtr<IDXGIDevice> dxgiDevice;
	m_device->QueryInterface(__uuidof(IDXGIDevice), (void**)dxgiDevice.GetAddressOf());
	if (dxgiDevice)
	{
		ComPtr<IDXGIAdapter> d3d10Adapter;
		dxgiDevice->GetAdapter(d3d10Adapter.GetAddressOf());
		DXGI_ADAPTER_DESC desc;
		d3d10Adapter->GetDesc(&desc);
		CryLogAlways("Game is rendering to device %ls", desc.Description);
	}

	CryLogAlways("Creating D3D11 device");
	LUID requiredAdapterLuid;
	D3D_FEATURE_LEVEL requiredLevel;
	gXR->GetD3D11Requirements(&requiredAdapterLuid, &requiredLevel);
	ComPtr<IDXGIFactory1> factory;
	HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)factory.GetAddressOf());
	if (hr != S_OK)
	{
		CryLogAlways("Failed to create DXGI factory: %i", hr);
		return;
	}
	ComPtr<IDXGIAdapter1> adapter;
	for (UINT idx = 0; factory->EnumAdapters1(idx, adapter.ReleaseAndGetAddressOf()) == S_OK; ++idx)
	{
		DXGI_ADAPTER_DESC1 desc;
		adapter->GetDesc1(&desc);
		if (desc.AdapterLuid.HighPart == requiredAdapterLuid.HighPart && desc.AdapterLuid.LowPart == requiredAdapterLuid.LowPart)
		{
			CryLogAlways("Found adapter for XR rendering: %ls", desc.Description);
			break;
		}
	}

	hr = D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
		D3D11_CREATE_DEVICE_SINGLETHREADED, &requiredLevel, 1, D3D11_SDK_VERSION,
		m_device11.ReleaseAndGetAddressOf(), nullptr, m_context11.ReleaseAndGetAddressOf());
	if (hr != S_OK)
	{
		CryLogAlways("Failed to create D3D11 device: %i", hr);
	}

	gXR->CreateSession(m_device11.Get());

	gVRRenderUtils->Shutdown();
	gVRRenderUtils->Init(m_device.Get());
}

void VRManager::CreateEyeTexture(int eye)
{
	Vec2i size = GetRenderSize();
	CryLogAlways("Creating eye texture %i: %i x %i", eye, size.x, size.y);
	CreateSharedTexture(m_eyeTextures[eye], m_eyeTextures11[eye], size.x, size.y, D3D10_BIND_RENDER_TARGET);
	if (!m_eyeTextures[eye])
		return;

	D3D10_SHADER_RESOURCE_VIEW_DESC srvDesc;
	srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	srvDesc.ViewDimension = D3D10_SRV_DIMENSION_TEXTURE2D;
	srvDesc.Texture2D.MipLevels = 1;
	srvDesc.Texture2D.MostDetailedMip = 0;
	CHECK_D3D10(m_device->CreateShaderResourceView(m_eyeTextures[eye].Get(), &srvDesc, m_eyeViews[eye].ReleaseAndGetAddressOf()));
}

void VRManager::CreateHUDTexture()
{
	Vec2i size = GetRenderSize();
	CryLogAlways("Creating HUD texture: %i x %i", size.x, size.y);
	CreateSharedTexture(m_hudTexture, m_hudTexture11, size.x, size.y);
}

void VRManager::CreateSharedTexture(ComPtr<ID3D10Texture2D> &texture, ComPtr<ID3D11Texture2D> &texture11, int width, int height, UINT extraBindings)
{
	if (!m_device || !m_device11)
		return;

	D3D10_TEXTURE2D_DESC desc = {};
	desc.Width = width;
	desc.Height = height;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.ArraySize = 1;
	desc.MipLevels = 1;
	desc.Usage = D3D10_USAGE_DEFAULT;
	desc.BindFlags = D3D10_BIND_SHADER_RESOURCE | extraBindings;
	desc.MiscFlags = D3D10_RESOURCE_MISC_SHARED_KEYEDMUTEX;
	HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, texture.ReleaseAndGetAddressOf());
	if (hr != S_OK)
	{
		CryLogAlways("D3D10 CreateTexture2D failed: %i", hr);
		return;
	}

	CryLogAlways("Sharing texture with D3D11...");
	ComPtr<IDXGIResource> dxgiRes;
	texture->QueryInterface(__uuidof(IDXGIResource), (void**)dxgiRes.GetAddressOf());
	HANDLE handle;
	dxgiRes->GetSharedHandle(&handle);
	hr = m_device11->OpenSharedResource(handle, __uuidof(ID3D11Texture2D), (void**)texture11.ReleaseAndGetAddressOf());
	if (hr != S_OK)
	{
		CryLogAlways("D3D11 OpenSharedResource failed: %i", hr);
	}
}

bool VRManager::CopyBackbufferToTexture(ID3D10Texture2D *target)
{
	// acquire and copy the current swap chain buffer to the HUD texture
	ComPtr<ID3D10Texture2D> backbuffer;
	m_swapchain->GetBuffer(0, __uuidof(ID3D10Texture2D), (void**)backbuffer.GetAddressOf());
	if (!backbuffer)
	{
		CryLogAlways("Error: failed to acquire current swapchain buffer");
		return false;
	}

	AcquireTextureSync(target, 0);

	D3D10_TEXTURE2D_DESC rtDesc;
	backbuffer->GetDesc(&rtDesc);
	if (rtDesc.SampleDesc.Count > 1)
	{
		m_device->ResolveSubresource(target, 0, backbuffer.Get(), 0, DXGI_FORMAT_R8G8B8A8_UNORM);
	}
	else
	{
		m_device->CopyResource(target, backbuffer.Get());
	}
	return true;
}

void VRManager::AcquireTextureSync(ID3D10Texture2D* target, int key)
{
	if (target == nullptr) return;
	ComPtr<IDXGIKeyedMutex> mutex;
	target->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)mutex.GetAddressOf());
	HRESULT hr = mutex->AcquireSync(key, 100);
	if (FAILED(hr))
	{
		CryLogAlways("Failed to sync D3D10 textures: %i", hr);
		++m_numFailedSyncs;
		if (m_numFailedSyncs > 200 && !m_shownSyncFailureMessage)
		{
			MessageBoxA(nullptr, "Cannot sync textures between the game and the VR runtime. If you are using MSI Afterburner / Rivatuner or similar overlays, disable them and restart the game.", "Render error", MB_OK);
			m_shownSyncFailureMessage = true;
		}
	}
}

void VRManager::AcquireTextureSync(ID3D11Texture2D* target, int key)
{
	if (target == nullptr) return;
	ComPtr<IDXGIKeyedMutex> mutex;
	target->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)mutex.GetAddressOf());
	HRESULT hr = mutex->AcquireSync(key, 100);
	if (FAILED(hr))
	{
		CryLogAlways("Failed to sync D3D11 textures: %i", hr);
		++m_numFailedSyncs;
		if (m_numFailedSyncs > 200 && !m_shownSyncFailureMessage)
		{
			MessageBoxA(nullptr, "Cannot sync textures between the game and the VR runtime. If you are using MSI Afterburner / Rivatuner or similar overlays, disable them and restart the game.", "Render error", MB_OK);
			m_shownSyncFailureMessage = true;
		}
	}
}

void VRManager::ReleaseTextureSync(ID3D10Texture2D* target, int key)
{
	if (target == nullptr) return;
	ComPtr<IDXGIKeyedMutex> mutex;
	target->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)mutex.GetAddressOf());
	CHECK_D3D10(mutex->ReleaseSync(key));
}

void VRManager::ReleaseTextureSync(ID3D11Texture2D* target, int key)
{
	if (target == nullptr) return;
	ComPtr<IDXGIKeyedMutex> mutex;
	target->QueryInterface(__uuidof(IDXGIKeyedMutex), (void**)mutex.GetAddressOf());
	CHECK_D3D10(mutex->ReleaseSync(key));
}

void VRManager::UpdateOffHandRayQuery()
{
	CPlayer* player = GetLocalPlayer();
	if (!player)
		return;
	IPhysicalEntity* physEnt = player->GetEntity()->GetPhysics();

	static const int obj_types = ent_all;
	static const unsigned int flags = rwi_stop_at_pierceable|rwi_colltype_any;

	Matrix34 handTransform = gVR->GetWorldControllerTransform(GetHandSide(OFF_HAND));
	Vec3 worldPos = handTransform.GetTranslation();
	Vec3 dir = handTransform.GetColumn1();
	m_offHandRayHitAny = gEnv->pPhysicalWorld->RayWorldIntersection(worldPos, 300.f * dir, obj_types, flags, &m_offHandRayHit, 1, physEnt) != 0;
	if (m_offHandRayHitAny)
	{
		IEntity* pointAt = gEnv->pEntitySystem->GetEntityFromPhysics(m_offHandRayHit.pCollider);
		m_pointAtEntityId = pointAt ? pointAt->GetId() : 0;
	}
	else
	{
		m_pointAtEntityId = 0;
	}
}
