#pragma once
#include <d3d10_1.h>
#include <dxgi.h>
#include <d3d11.h>
#include <wrl/client.h>

#include "EVRHand.h"
#include "VRWeaponEquipment.h"
#include "HUD/HUD.h"

#undef GetUserName
#undef PlaySound
#undef min
#undef max
#undef small
#undef DrawText
#undef GetMessage

using Microsoft::WRL::ComPtr;

class COffHand;

class VRManager
{
public:
	~VRManager();

	bool Init();
	bool IsInitialized() const { return m_initialized; }
	void Shutdown();

	void ReinitializeXR();

	void AwaitFrame();

	void CaptureEye(int eye);
	void CaptureHUD();

	IDXGISwapChain* GetSwapChain() const { return m_swapchain.Get(); }
	void SetSwapChain(IDXGISwapChain *swapchain);
	void FinishFrame(bool didRenderThisFrame);

	Vec2i GetRenderSize() const;

	Vec3 EstimateShoulderPosition(int side, const Vec3& handPos, float minDistance, float maxDistance);

	void ModifyViewCamera(int eye, CCamera& cam);
	void ModifyViewCameraFor3DCinema(int eye, CCamera& cam);
	void ModifyViewForBinoculars(SViewParams& view);
	void ModifyCameraFor2D(CCamera& cam);
	void ModifyWeaponPosition(CPlayer* player, Ang3& weaponAngles, Vec3& weaponPosition, bool slave = false);
	Matrix34 GetControllerTransform(int side);
	Matrix34 GetWorldControllerTransform(int side);
	Matrix34 GetControllerWeaponTransform(int side);
	Matrix34 GetTwoHandWeaponTransform();
	Matrix34 GetWorldControllerWeaponTransform(int side);
	Quat GetMovementControllerQuat();
	Vec3 GetControllerVelocity(int side);
	Vec3 GetControllerWorldVelocity(int side);
	void ModifyPlayerEye(CPlayer* pPlayer, Vec3& eyePosition, Vec3& eyeDirection);
	Quat GetHMDQuat();

	RectF GetEffectiveRenderLimits(int eye);

	Matrix33 GetReferenceTransform() const;
	Vec3 GetHmdOffset() const;
	float GetHmdYawOffset() const;

	Matrix34 GetBaseVRTransform(bool smooth) const;

	void UpdateReferenceOffset(const Vec3& offset);
	void UpdateReferenceYaw(float yaw);

	Matrix34 GetEyeTransform(int eye) const;
	Matrix34 GetBinocularEyeTransform(int eye) const;
	float GetBinocularZoomScale() const;

	EStance GetPhysicalStance() const;

	void Update();
	bool RecalibrateView();

	void SetHudInFrontOfPlayer();
	void SetHudAttachedToHead(float distance = 2.f);
	void SetHudAttachedToOffHand();
	void SetHudAttachedToWeaponHand();
	void SetVehicleHud();

	void CalcWeaponArmIK(int side, ISkeletonPose* skeleton, CWeapon* weapon);
	ISkeletonPose* GetRightPistolSupportPose() const;

	void UpdateWeaponGrip(CPlayer* player, bool mainGripDown, bool offGripDown, bool mainGripPressed, bool offGripPressed);
	void ResetWeaponGrip();
	bool UsesIndependentPistolGrip(const CItem& item) const;
	int GetPistolHand(EntityId itemId) const;
	bool IsPistolEquipped(EntityId itemId) const;
	int GetPistolSupportHand() const;
	CWeapon* GetHeldPistol(int side) const;
	bool IsMainHandGrippingWeapon() const { return m_grippedWeapon && !m_mainHandReleased; }
	void TryGrabWeaponWithOffHand();
	void DetachOffHandFromWeapon();
	bool IsOffHandGrabbingWeapon() const;
	bool IsWeaponHeldOnlyByOffHand(EntityId weaponId) const { return weaponId && m_offHandWeapon == weaponId && m_mainHandReleased; }
	bool CanCycleWeaponSlot();
	void CycleWeaponSlot();
	float GetFistGripAmount(int side);
	void SerializeWeaponSlots(TSerialize ser, EntityId playerId);
	void UpdateGrenadeGrip(CPlayer* player, const bool (&gripDown)[2], const bool (&gripPressed)[2], const bool (&triggerDown)[2]);
	bool IsHoldingGrenade(int side) const { return m_grenadeHand == side; }
	bool CanCycleGrenade(int side) const;
	void CycleGrenade(int side);
	void PauseGrenadeInput();
	void ResetGrenadeGrip();
	void DrawGrenadeArc() const;

	CPlayer* GetLocalPlayer() const;

	int GetHandSide(EVRHand hand) const;
	bool IsHandNearHead(EVRHand hand, float maxDist = .25f);
	bool IsHandNearShoulder(EVRHand hand);
	bool IsHandNearHip(EVRHand hand);
	bool IsHandBehindBack(EVRHand hand);
	bool IsHandNearChest(EVRHand hand);

	const ray_hit* GetPointAtPoint(float maxDist = 0) const;
	EntityId GetPointAtEntityId() const { return m_pointAtEntityId; }

private:
	bool m_initialized = false;
	ComPtr<ID3D10Device1> m_device;
	ComPtr<IDXGISwapChain> m_swapchain;
	ComPtr<ID3D10Texture2D> m_eyeTextures[2];
	ComPtr<ID3D10ShaderResourceView> m_eyeViews[2];
	ComPtr<ID3D10Texture2D> m_hudTexture;

	// D3D11 resources for OpenXR submission
	ComPtr<ID3D11Device> m_device11;
	ComPtr<ID3D11DeviceContext> m_context11;
	ComPtr<ID3D11Texture2D> m_eyeTextures11[2];
	ComPtr<ID3D11Texture2D> m_hudTexture11;
	bool m_acquiredRenderSyncs = false;

	void UpdateSmoothedPlayerHeight();

	float m_prevViewYaw = 0;
	Quat m_binocularViewRotation = Quat(IDENTITY);
	bool m_binocularViewValid = false;
	mutable float m_updatedViewYaw = 0;

	void InitDevice(IDXGISwapChain* swapchain);
	void CreateEyeTexture(int eye);
	void CreateHUDTexture();
	void CreateSharedTexture(ComPtr<ID3D10Texture2D>& texture, ComPtr<ID3D11Texture2D>& texture11, int width, int height);
	void CopyBackbufferToTexture(ID3D10Texture2D *target);

	void AcquireTextureSync(ID3D10Texture2D* target, int key);
	void AcquireTextureSync(ID3D11Texture2D* target, int key);
	void ReleaseTextureSync(ID3D10Texture2D* target, int key);
	void ReleaseTextureSync(ID3D11Texture2D* target, int key);

	Ang3 m_smoothedWeaponAngles;

	Vec3 m_referencePosition;
	float m_referenceYaw = 0;
	Matrix34 m_fixedHudTransform;
	bool m_fixedPositionInitialized = false;
	float m_hmdReferenceHeight = 0;

	bool m_wasInMenu = false;

	enum class WeaponSlot { Shoulder, Hip, Explosives, None };
	WeaponSlot GetWeaponSlot();
	WeaponSlot GetWeaponSlot(const CWeapon& weapon) const;
	void SelectSlotWeapon(CPlayer& player, WeaponSlot slot, bool cycle);
	bool UpdatePistolGrips(CPlayer& player, const bool (&down)[2], const bool (&pressed)[2]);
	bool UpdatePistolSupportGrip(CWeapon& pistol, int side, const bool (&down)[2], const bool (&pressed)[2]);
	void SampleRightPistolSupportPose();
	void StowPistol(CPlayer* player, int side);
	void TryGrabWeaponWithOffHand(CWeapon& weapon, int side);
	Matrix34 GetOffHandWeaponTransform();

	EntityId m_slotPlayer = 0;
	EntityId m_slotItems[static_cast<int>(WeaponSlot::None)] = {};
	EntityId m_grippedWeapon = 0;
	VRWeaponEquipment m_weaponEquipment;
	EntityId m_offHandWeapon = 0;
	bool m_mainHandReleased = false;
	Matrix34 m_offHandToWeapon = Matrix34(IDENTITY);
	_smart_ptr<ICharacterInstance> m_rightPistolSupportCharacter;
	bool m_rightPistolSupportReady = false;

	bool IsHandHoldingWeapon(int side) const;
	void UpdateGrenadeModel(COffHand& offHand, int mode, const Matrix34& transform, bool useMeshPivot = false);
	bool AttachGrenadeToHand(IStatObj* model);
	void DetachGrenadeFromHand();
	float StartGrenadeGripAnimation(const char* name);
	void SampleGrenadeGripAnimation(float phase);
	Vec3 SampleGrenadeHand(int side);
	void UpdateGrenadeAim(int side, const Vec3& aimPosition, const Vec3& shoulder, const Vec3& gaze);

	struct GrenadeHandSample
	{
		Vec3 position;
		double time;
	};
	GrenadeHandSample m_grenadeSamples[12];
	int m_grenadeSampleCount = 0;
	Vec3 m_grenadeTrackingVelocity = Vec3(ZERO);
	Matrix34 m_grenadeHandMount = Matrix34(IDENTITY);
	bool m_grenadeHandMountValid = false;
	EntityId m_grenadeAttachmentWeapon = 0;
	int m_grenadeAttachmentSide = -1;
	int m_grenadeHand = -1;
	int m_heldGrenadeMode = -1;
	EntityId m_grenadeOwner = 0;
	EntityId m_grenadeModel = 0;
	int m_grenadeModelMode = -1;
	_smart_ptr<ICharacterInstance> m_grenadeGripCharacter;
	int m_grenadeReleaseHand = -1;
	float m_grenadeReleaseStart = 0.f;
	float m_grenadeReleaseDuration = 0.f;
	bool m_grenadeNearby[2] = {};
	bool m_grenadeTriggerReady = false;
	bool m_grenadeArmed = false;
	float m_grenadeFuseEnd = 0.f;
	float m_nextGrenadeTick = 0.f;
	bool m_grenadeAimAllowed = false;
	bool m_grenadeAimActive = false;
	double m_lastGrenadeSwing = -1.0;
	Vec3 m_grenadeAimDirection = Vec3(0, 1, 0);
	Vec3 m_grenadeArc[105];
	unsigned int m_grenadeArcCount = 0;

	int m_smoothHeightType = 0;
	float m_smoothedHeight = 0;
	float m_smoothedHeightOffset = 0;

	void UpdateOffHandRayQuery();
	ray_hit m_offHandRayHit;
	bool m_offHandRayHitAny = false;
	EntityId m_pointAtEntityId;

	int m_numFailedSyncs = 0;
	bool m_shownSyncFailureMessage = false;
};

extern VRManager* gVR;
