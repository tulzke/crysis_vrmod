#pragma once
#include <d3d10_1.h>
#include <dxgi.h>
#include <d3d11.h>
#include <wrl/client.h>

#include "EVRHand.h"
#include "VRMountedAim.h"
#include "VRWeaponEquipment.h"
#include "HUD/HUD.h"

#undef GetUserName
#undef PlaySound
#undef min
#undef max
#undef small
#undef DrawText
#undef GetMessage

#include "VRPhysics.h"

using Microsoft::WRL::ComPtr;

class COffHand;
struct SPlayerStats;

struct BinocularProjection
{
	Matrix34 hudPose = Matrix34(IDENTITY);
	float distance = 3.f;
	float height = 3.f;
	Vec2 halfFovTan = Vec2(1.f, 1.f);
	Vec2 centerTan[2] = { Vec2(0.f, 0.f), Vec2(0.f, 0.f) };
	float verticalFov = 1.f;
	float eyeOffset = 0.f;
};

class VRManager
{
public:
	~VRManager();

	bool Init();
	bool IsInitialized() const { return m_initialized; }
	void Shutdown();

	void ReinitializeXR();

	void AwaitFrame();

	// Borrowed D3D10 target. FinishFrame hands the texture to D3D11.
	ID3D10Texture2D* CaptureEye(int eye);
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
	void ModifyWeaponPositions(CPlayer* player, SPlayerStats& stats);
	void UpdateHandCollisions(CPlayer* player);
	Matrix34 GetControllerTransform(int side);
	Matrix34 GetWorldControllerTransform(int side);
	Matrix34 GetControllerWeaponTransform(int side);
	Matrix34 GetWorldControllerWeaponTransform(int side);
	Quat GetMovementControllerQuat();
	Vec3 GetControllerVelocity(int side, Vec3* angularVelocity = nullptr);
	Vec3 GetControllerWorldVelocity(int side, Vec3* angularVelocity = nullptr);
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
	const BinocularProjection& GetBinocularProjection() const { return m_binocularProjection; }

	EStance GetPhysicalStance() const;

	void Update();
	bool RecalibrateView();

	void SetHudInFrontOfPlayer();
	void SetHudAttachedToHead(float distance = 2.f);
	void SetHudAttachedToOffHand();
	void SetHudAttachedToWeaponHand();
	void SetVehicleHud();

	void CalcWeaponArmIK(int side, ISkeletonPose* skeleton, CWeapon* weapon);
	CWeapon* GetMountedGun(CPlayer* player, EntityId selecting = 0) const;
	EntityId MountedGunId() const { return m_mountedGun.weapon; }
	bool HasMountedGrip(int side) const { return m_mountedGun.held[side]; }
	void ResetMountedGun(bool keepView);
	void SyncMountedGunPose() const;
	float MountedVehicleTurnSpeed() const;
	void UpdateMountedGun(CPlayer& player, CWeapon& gun, const bool (&down)[2],
		const bool (&pressed)[2], bool stabilize, float turn);
	Ang3 MountedGunRotation(CPlayer& player) const;
	ISkeletonPose* GetRightPistolSupportPose() const;

	bool BeginWeaponAccessories(CWeapon& weapon, const std::vector<CHUD::SWeaponAccessorySlot>& slots);
	void EndWeaponAccessories();
	bool IsWeaponMenuActive() const { return m_weaponMenu.weapon != 0; }
	bool IsWeaponMenuOwner(EntityId id) const { return id && id == m_weaponMenu.weapon; }
	bool IsWeaponMenuModel(EntityId id) const { return id && id == m_weaponMenu.model; }
	bool IsWeaponMenuHidden(EntityId id) const { return id && id == m_weaponMenu.hidden; }
	int GetWeaponMenuHand() const { return m_weaponMenu.pointer; }
	void UpdateWeaponAccessories(bool visible, bool inputValid, bool triggerDown);
	void DrawWeaponAccessories(ID3D10Texture2D* eye, const CCamera& camera, struct ImFont* font) const;

	void UpdateWeaponGrip(CPlayer* player, bool mainGripDown, bool offGripDown, bool mainGripPressed, bool offGripPressed);
	void UpdateWeaponInertia(CPlayer* player);
	int UpdateWeaponStabilization(const bool (&triggerDown)[2]);
	void ResetWeaponStabilization() { m_stabilizedGrip = StabilizedGrip{}; }
	int UpdateScopeDial(CPlayer* player, const bool (&down)[2], const bool (&pressed)[2], const bool (&valid)[2]);
	void ReleaseScopeDial() { m_scopeDial = ScopeDial{}; }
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
	void UpdateManualReload(CPlayer* player, const bool (&down)[2], const bool (&pressed)[2],
		const bool (&valid)[2]);
	void CancelManualReload();
	void EjectPistolMagazine(CWeapon& weapon);
	void EjectSmgMagazine(CWeapon& weapon);
	bool ReleasePistolSlide(CWeapon& weapon);
	bool IsPistolSlideHeld(EntityId id) const { return m_manualReload.weapon == id && IsVRBoltHeld(); }
	bool IsReloadingByHand(EntityId id) const { return m_manualReload.weapon == id && m_manualReload.side >= 0; }
	bool IsManualReloadHand(int side) const
	{
		return side == m_manualReload.side
			|| (m_shotgunGrip.weapon && m_shotgunGrip.loaded && side == GetHandSide(OFF_HAND));
	}
	bool IsVRBoltHeld() const { return m_manualReload.gesture == ReloadGesture::Bolt || m_manualReload.gesture == ReloadGesture::BoltRelease; }
	void PostProcessManualReload(CWeapon& weapon, ICharacterInstance& character);
	bool GetManualReloadWrist(CWeapon& weapon, int side, QuatT& wrist) const;
	bool ApplyManualReloadFingers(CWeapon& weapon, int side, ISkeletonPose& skeleton);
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

	struct ViewDistanceRatio
	{
		ICVar* cvar = nullptr;
		float base = 0.f;
		float applied = 0.f;
	};
	ViewDistanceRatio m_viewDistanceRatios[3];
	float m_viewDistanceFov = 0.f;
	int m_viewDistancePercent = 0;
	void UpdateViewDistance();
	void UpdateFirstPersonDepth();

	void UpdateSmoothedPlayerHeight();

	float m_prevViewYaw = 0;
	// Keep the filters in stage space so turning and player movement take effect immediately.
	struct AimPose
	{
		Quat rotation = Quat(IDENTITY);
		Vec3 position = Vec3(ZERO);
		float rotationFollow = 0.f;
		float positionFollow = 0.f;
		bool valid = false;
		void Update(const Quat& target, const Vec3& center, float dt, float slowRate,
			float fastRotationRate, float fastPositionRate, float holdDegrees, float holdMeters);
	};
	AimPose m_binocularView;
	struct WeaponInertia : AimPose
	{
		EntityId weapon = 0;
		int hand = -1;
		bool twoHands = false;
	};
	WeaponInertia m_weaponInertia;
	struct StabilizedGrip : AimPose
	{
		Quat gripStart = Quat(IDENTITY);
		QuatT aimStart = QuatT(IDENTITY);
		float releaseProgress = 0.f;
		void Track(const QuatT& grip, float dt, float smoothingMs, float sensitivity, float radius);
		void Release(const QuatT& grip, float dt);
	};
	StabilizedGrip m_stabilizedGrip;
	struct ScopeDial
	{
		EntityId weapon = 0;
		int hand = -1;
		bool held = false;
		bool atStop = false;
		float blend = 0.f;
		float angle = 0.f;
		float overtravel = 0.f;
		Quat previous = Quat(IDENTITY);
	} m_scopeDial;
	bool GetScopeDialWrist(CWeapon& weapon, int side, QuatT& wrist) const;
	struct MountedGun
	{
		EntityId weapon = 0;
		bool held[2] = {};
		VRMountedAim aim;
		Matrix34 view = Matrix34(IDENTITY);
		Vec3 eyeOffset = Vec3(ZERO);
		float mountYaw = 0.f;
		EntityId jeep = 0;
		Matrix34 gunInJoint = Matrix34(IDENTITY);
	};
	MountedGun m_mountedGun;
	int StabilizeGrip(const QuatT& grip, int support, bool pressed);
	BinocularProjection m_binocularProjection;
	float m_binocularInverseDepth = 0.f;
	void UpdateBinocularPose(const Quat& head, const Vec3& center, float zoomScale, float hold);
	Matrix34 GetBinocularCenterTransform() const;
	void UpdateBinocularProjection();
	mutable float m_updatedViewYaw = 0;

	void InitDevice(IDXGISwapChain* swapchain);
	void CreateEyeTexture(int eye);
	void CreateHUDTexture();
	void CreateSharedTexture(ComPtr<ID3D10Texture2D>& texture, ComPtr<ID3D11Texture2D>& texture11, int width, int height, UINT extraBindings = 0);
	bool CopyBackbufferToTexture(ID3D10Texture2D *target);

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

	struct AccessoryControl
	{
		struct Option { string id, label; };
		string name, bone;
		std::vector<Option> options;
		int selected = 0;
		float rowDirection = 1.f;
		Vec3 offset = Vec3(ZERO);
		int parent = -1;
		Vec3 mount = Vec3(ZERO);
		Vec3 Anchor(CWeapon& model) const;
	};
	struct WeaponMenu
	{
		// The engine always modifies the master, even if only its paired pistol is drawn.
		EntityId weapon = 0, model = 0, hidden = 0;
		int pointer = -1;
		std::vector<AccessoryControl> controls;
		int expanded = -1, hovered = -1;
		bool triggerReady = false;
		bool visible = false;
		bool handValid = false;
		Vec3 right = Vec3(ZERO), up = Vec3(ZERO);
		Matrix34 wrist = Matrix34(IDENTITY);
		Vec3 fingers[5][4] = {};
		_smart_ptr<ICharacterInstance> mountPose;
		int mountAnimation = -1;
	} m_weaponMenu;
	void SampleWeaponMounts();

	enum class WeaponSlot { Shoulder, Hip, Explosives, None };
	WeaponSlot GetWeaponSlot();
	WeaponSlot GetWeaponSlot(const CWeapon& weapon) const;
	void SelectSlotWeapon(CPlayer& player, WeaponSlot slot, bool cycle);
	bool UpdatePistolGrips(CPlayer& player, const bool (&down)[2], const bool (&pressed)[2]);
	bool UpdatePistolSupportGrip(CWeapon& pistol, int side, const bool (&down)[2], const bool (&pressed)[2]);
	void SampleRightPistolSupportPose();
	void StowPistol(CPlayer* player, int side);
	void TryGrabWeaponWithOffHand(CWeapon& weapon, int side);
	Matrix34 GetTwoHandGripInStage(const CWeapon& weapon, int weaponHand) const;
	Matrix34 GetWeaponGripInStage(const CWeapon& weapon, int hand, bool twoHands) const;
	Matrix34 GetWeaponGripInPlayer(const CWeapon& weapon, int hand) const;
	Matrix34 GetInteractionWeaponInPlayer(CWeapon& weapon, int support);
	Matrix34 StageToPlayer(const Matrix34& pose) const;
	Matrix34 GetOffHandWeaponTransform(CWeapon& weapon, bool record = false);
	void ModifyWeaponPosition(CPlayer* player, Ang3& weaponAngles, Vec3& weaponPosition, bool slave);
	Vec3 WeaponCollisionOffset(CWeapon& weapon, const Matrix34& pose, bool record = false);
	Vec3 ResolvePalmContact(CWeapon& weapon, int side, const Vec3& desired, bool record);
	struct WeaponContact
	{
		EntityId id = 0;
		VRPhysics::WeaponShape shape;
		double time = 0;
	} m_weaponContact[2];
	struct HandContact
	{
		bool valid = false;
		Vec3 world = Vec3(ZERO);
		EntityId weapon = 0;
		Vec3 palmInWeapon = Vec3(ZERO);
	} m_handContact[2];
	Vec3 m_contactBase = Vec3(ZERO);
	double m_contactTime = 0;
	Vec3 m_handOffset[2] = { Vec3(ZERO), Vec3(ZERO) };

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
	Matrix34 GetGrenadePickupTransform() const;
	CWeapon* GetGrenadeHandWeapon() const;
	static void SyncEquipmentCloak(IEntity& model, CPlayer* owner);
	void UpdateGrenadeModel(COffHand& offHand, int mode, const Matrix34& transform, bool useMeshPivot = false);
	bool AttachGrenadeToHand(IStatObj* model);
	void DetachGrenadeFromHand();
	float StartGrenadeGripAnimation(const char* name);
	void SampleGrenadeGripAnimation(float phase);
	static float StartGripAnimation(ICharacterInstance& character, const char* name);
	static bool SampleGripAnimation(ICharacterInstance& character, float phase);

	enum class ReloadGesture { None, Extract, HeldMagazine, Seating, Bolt, BoltRelease, Seated, HeldShell, InsertShell, InsertPistolMagazine, InsertSmgMagazine };
	enum class BoltGrip { Stock, IndexFist, PinkyFist };
	struct ReloadRig
	{
		_smart_ptr<ICharacterInstance> magazinePose;
		_smart_ptr<ICharacterInstance> ejectPose;
		EntityId ejectWeapon = 0;
		float ejectTime = 0.f;
		bool ejectClick = false;
		_smart_ptr<ICharacterInstance> boltPose;
		QuatT magazineToWrist[2] = { QuatT(IDENTITY), QuatT(IDENTITY) };
		Vec3 magazineGrip = Vec3(ZERO);
		QuatT magazineSocket = QuatT(IDENTITY);
		QuatT boltToWrist[2] = { QuatT(IDENTITY), QuatT(IDENTITY) };
		Vec3 boltAxis = Vec3(0, -1, 0);
		float boltTravel = 0.f;
		float reloadClipDuration = 0.f;
		float boltReturnSeconds = 0.f;
		float retryAfter = 0.f;
		bool reportedMissingReloadPose = false;
		int gripSamplingStage = 0;
		uint32 gripSamplingFrame = 0;
		float nextGripSampleTime = 0.f;
		Vec3 magazineHandStart = Vec3(ZERO);
		Vec3 boltHandStart = Vec3(ZERO);
		struct BoltJoint
		{
			QuatT closed, rear;
		} boltJoints[4];
		bool ready = false;
	};
	struct ReloadInteraction
	{
		EntityId weapon = 0;
		const IFireMode* fireMode = nullptr;
		IEntityClass* ammo = nullptr;
		int side = -1;
		ReloadGesture gesture = ReloadGesture::None;
		Vec3 start = Vec3(ZERO);
		QuatT wrist = QuatT(IDENTITY);
		QuatT magazineInWeapon = QuatT(IDENTITY);
		QuatT heldWristWorld = QuatT(IDENTITY);
		QuatT controllerToWrist = QuatT(IDENTITY);
		int removedRounds = -1; // -1 for a fresh magazine from the pouch
		bool ejectHeld = false;
		bool inserting = false;
		float directionDepth = 0.f;
		float seatDepth = 0.f;
		float seatProgress = 0.f;
		QuatT seatOffset = QuatT(IDENTITY);
		float alignment = 0.f;
		float boltStart = 0.f;
		float boltProgress = 0.f;
		float boltSoundExtreme = 0.f;
		bool boltSoundBack = false;
		float boltPoseProgress = 0.f;
		float stowPhase = 0.f;
		BoltGrip boltGrip = BoltGrip::Stock;
		bool mirrorBolt = false;
		Vec3 fistContact = Vec3(ZERO);
		bool boltFoldActive = false;
		bool boltPullReady = false;
		bool reachedRear = false;
		bool aligned = false;

		bool IsHandlingMagazine() const
		{
			return gesture == ReloadGesture::Extract || gesture == ReloadGesture::HeldMagazine
				|| gesture == ReloadGesture::Seating || gesture == ReloadGesture::InsertSmgMagazine;
		}
	};
	ReloadRig m_reloadRigs[4];
	struct PistolRig
	{
		_smart_ptr<ICharacterInstance> magazinePose, slidePose;
		float loadDuration = 0.f;
		uint32 sampleFrame = 0;
		float retryAfter = 0.f;
		bool ready = false;
		bool hasSlidePose = false;
		QuatT wristToMagazine[2] = { QuatT(IDENTITY), QuatT(IDENTITY) };
		QuatT magazineWorld = QuatT(IDENTITY);
		EntityId displayWeapon = 0;
	};
	struct MagazineDrop
	{
		EntityId weapon = 0;
		QuatT world = QuatT(IDENTITY);
		Vec3 velocity = Vec3(ZERO);
		float elapsed = 0.f;
		bool guided = false; // Still inside the SMG grip, in receiver space.

		void Update(float dt, bool active);
	};
	PistolRig m_pistolRig;
	MagazineDrop m_pistolDrops[2];
	MagazineDrop m_rifleDrop;
	QuatT SmgEjectionPose(CWeapon& weapon, const QuatT& receiver, const QuatT& socket);
	bool PreparePistolRig();
	void UpdatePistolReload(const bool (&down)[2], const bool (&pressed)[2], const bool (&valid)[2]);
	void PostProcessPistol(CWeapon& weapon, ISkeletonPose& live);
	struct ShotgunRig
	{
		_smart_ptr<ICharacterInstance> shellPose, pumpPose;
		float loadDuration = 0.f;
		QuatT leverRest = QuatT(IDENTITY);
		float travel = 0.1f;
		QuatT wristToShell[2] = { QuatT(IDENTITY), QuatT(IDENTITY) };
		QuatT thumbToShell = QuatT(IDENTITY);
		QuatT shellWorld = QuatT(IDENTITY);
		EntityId displayWeapon = 0;
		QuatT pumpWrist = QuatT(IDENTITY);
		EntityId pumpHandWeapon = 0;
		bool ready = false;
		uint32 sampleFrame = 0;
		float retryAfter = 0.f;
	};
	struct ShotgunGrip
	{
		EntityId weapon = 0;
		float span = 0.f;
		bool unlocked = false;
		bool loaded = false;
		float soundExtreme = 0.f;
		bool pulling = false;
	};
	ShotgunRig m_shotgunRig;
	ShotgunGrip m_shotgunGrip;
	bool PrepareShotgunRig();
	void UpdateShotgunReload(CWeapon& weapon, const bool (&down)[2], const bool (&pressed)[2], const bool (&valid)[2]);
	void PostProcessShotgun(CWeapon& weapon, ISkeletonPose& live);
	static void PlayReloadSound(CWeapon& weapon, const char* event, unsigned int startMs = 0);
	static void ReloadPulse(int side, float amplitude);
	static QuatT WristRelativeTo(ISkeletonPose& pose, const QuatT& part, int sourceSide, int targetSide);
	ReloadInteraction m_manualReload;
	EntityId m_reloadMagazineModel = 0;
	EntityId m_reloadPouchModel = 0;
	ReloadRig* GetReloadRig(CWeapon& weapon);
	void RefreshReloadGripPose(ReloadRig& rig, int profileIndex);
	IEntity* PrepareReloadMagazineModel(EntityId& id, const char* mesh, const Vec3& position);
	void HideRifleReloadModels();
	void DropReloadMagazine(const Matrix34& weaponInPlayer, const char* mesh, bool isFY71, int hand);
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
