#pragma once
#include <openxr/openxr.h>

#include "EVRHand.h"
#include "IActionMapManager.h"

class CWeapon;
class CPlayer;

class OpenXRInput
{
public:
	void Init(XrInstance instance, XrSession session, XrSpace space);
	void Shutdown();

	void Update();
	void ResetWeaponInput();

	Matrix34 GetControllerTransform(int hand);
	Matrix34 GetControllerWeaponTransform(int hand);
	Vec3 GetControllerVelocity(int hand, Vec3* angularVelocity = nullptr);

	void EnableHandMovementForQuickMenu();
	void DisableHandMovementForQuickMenu();

	float GetGripAmount(int side) const;
	float GetSqueezeAmount(int side) const { return m_gripAmount[side]; }
	bool HasControllerPose(int side) const { return m_controllerPoseValid[side]; }
	const Vec3& GetRawControllerPosition(int side) const { return m_rawControllerPos[side]; }

	void SendHapticEvent(EVRHand hand, float duration, float amplitude, float frequency = XR_FREQUENCY_UNSPECIFIED);
	void SendHapticEvent(float duration, float amplitude, float frequency = XR_FREQUENCY_UNSPECIFIED);
	void StopHaptics(EVRHand hand);
	void StopHaptics();

private:
	struct BooleanAction
	{
		XrAction handle = XR_NULL_HANDLE;
		ActionId* onPress = nullptr;
		ActionId* onLongPress = nullptr;
		bool sendRelease = true;
		bool sendLongRelease = true;
		bool pressOnRelease = false;
		float longPressActivationTime = 0.25f;
		bool longPressActive = false;
		bool cycleSlotOnShortPress = false;
		float timePressed = -1;
	};

	XrInstance m_instance = XR_NULL_HANDLE;
	XrSession m_session = XR_NULL_HANDLE;
	XrSpace m_trackingSpace = XR_NULL_HANDLE;

	XrActionSet m_ingameSet = XR_NULL_HANDLE;
	XrAction m_controller[2] = {};
	XrAction m_moveX = XR_NULL_HANDLE;
	XrAction m_moveY = XR_NULL_HANDLE;
	XrAction m_rotateYaw = XR_NULL_HANDLE;
	XrAction m_rotatePitch = XR_NULL_HANDLE;
	XrAction m_jumpCrouch = XR_NULL_HANDLE;
	XrAction m_grip[2] = {};
	XrAction m_trigger[2] = {};
	XrAction m_haptics[2] = {};
	BooleanAction m_primaryFire;
	BooleanAction m_sprint;
	BooleanAction m_reload;
	BooleanAction m_menu;
	BooleanAction m_suitMenu;
	BooleanAction m_offHandGrenadeType;
	BooleanAction m_offHandTrigger;
	BooleanAction m_gripUse;
	BooleanAction m_nightvision;
	BooleanAction m_melee;
	BooleanAction m_grenades;
	XrSpace m_gripSpace[2] = {};

	XrActionSet m_menuSet = XR_NULL_HANDLE;
	BooleanAction m_menuClick;
	BooleanAction m_menuBack;
	BooleanAction m_dropWeapon;

	XrActionSet m_vehicleSet = XR_NULL_HANDLE;
	BooleanAction m_vecBoost;
	BooleanAction m_vecAfterburner;
	BooleanAction m_vecSecondaryFire;
	BooleanAction m_vecAscend;
	BooleanAction m_vecHorn;
	BooleanAction m_vecLights;
	BooleanAction m_vecExit;
	BooleanAction m_vecSwitchSeatView;

	float m_gripAmount[2] = {};
	float m_triggerAmount[2] = {};
	bool m_gripDown[2] = {};
	bool m_gripPressed[2] = {};
	bool m_gripReleasedWhilePaused[2] = {};
	bool m_weaponInputActive = false;
	bool m_meleeSwingSpent[2] = {};
	bool m_primaryFireActive = false;
	bool m_primaryFireReady = false;
	bool m_pistolTriggerReady[2] = {};
	EntityId m_pistolFiring[2] = {};
	bool m_triggerDown[2] = {};
	bool m_weaponTriggerCaptured[2] = {};
	bool m_binocularTriggerCaptured = false;
	bool m_grenadeTypeButtonCaptured[2] = {};
	float m_grenadeTypePressedAt[2] = { -1.f, -1.f };

	bool m_wasJumpActive = false;
	bool m_wasCrouchActive = false;
	int m_snapTurnState = 0;

	static const int MOUSE_SAMPLE_COUNT = 10;
	Vec2 m_hudMousePosSamples[MOUSE_SAMPLE_COUNT];
	int m_curMouseSampleIdx = 0;

	bool m_quickMenuActive = false;
	Vec3 m_quickMenuInitialHandPosition;

	Vec3 m_controllerPos[2] = { Vec3(ZERO), Vec3(ZERO) };
	Vec3 m_rawControllerPos[2] = { Vec3(ZERO), Vec3(ZERO) };
	Quat m_controllerRot[2] = { Quat(IDENTITY), Quat(IDENTITY) };
	bool m_controllerPoseValid[2] = {};

	void CreateInputActions();
	void SuggestBindings();
	void AttachActionSets();
	void CreateBooleanAction(XrActionSet actionSet, BooleanAction& action, const char* name, const char* description, ActionId* onPress, ActionId* onLongPress = nullptr, bool sendRelease = true, bool sendLongRelease = true, bool pressOnRelease = false, float longPressActivationTime = 0.25f);
	void UpdateMeleeAttacks();
	void UpdateIngameActions();
	void UpdateVehicleActions();
	void UpdateMountedActions(CPlayer& player, CWeapon& gun);
	int PollSnapTurn(float yaw);
	void UpdateMenuActions();
	void UpdateHUDActions();
	void UpdatePlayerMovement();
	void UpdateGripAmount();
	void PauseWeaponInput(bool keepMountedView = false);
	void UpdatePrimaryFire(bool enabled);
	void UpdatePistolInput(int side, CWeapon* pistol, BooleanAction& reload);
	void ReleasePistolTrigger(int side);
	bool UpdateGrenadeTypeButton(BooleanAction& action, int side, bool occupied);
	void ReleasePrimaryFire();
	void UpdateWeaponScopes();
	XrActionStateBoolean ReadBooleanAction(const BooleanAction& action);
	void UpdateBooleanAction(BooleanAction& action, bool cycleSlotOnShortPress = false);
	void UpdateBooleanActionForMenu(BooleanAction& action, EDeviceId device, EKeyId key);
	void UpdateControllerPoses();

	bool CalcControllerHudIntersection(int hand, float& x, float& y);

	void DestroyAction(XrAction& action);
};
