#include "StdAfx.h"
#include "OpenXRInput.h"

#include "GameActions.h"
#include "GameCVars.h"
#include "imgui.h"
#include "IPlayerInput.h"
#include "OpenXRRuntime.h"
#include "Player.h"
#include "PlayerInput.h"
#include "VRHaptics.h"
#include "VRManager.h"
#include "VRRenderer.h"
#include "Weapon.h"
#include "HUD/HUD.h"
#include "Menus/FlashMenuObject.h"

extern bool XR_CheckResult(XrResult result, const char* description, XrInstance instance = XR_NULL_HANDLE);
extern Matrix34 OpenXRToCrysis(const XrQuaternionf& orientation, const XrVector3f& position);
extern Vec3 OpenXRToCrysis(const XrVector3f& position);

namespace
{
	std::string replace_all(std::string input, const std::string& search, const std::string& replace)
	{
		if (search.empty())
			return input;

		size_t pos = 0;
		while ((pos = input.find(search, pos)) != std::string::npos)
		{
			input.replace(pos, search.length(), replace);
			pos += replace.length();
		}
		return input;
	}
}

class SuggestedProfileBinding
{
public:
	SuggestedProfileBinding(XrInstance instance, bool hasXYButtonsOnLeft) : m_instance(instance), m_hasXYButtonsOnLeft(hasXYButtonsOnLeft) {}

	void AddBinding(XrAction action, const char* binding)
	{
		const char* weaponHand = g_pGameCVars->vr_weapon_hand == 0 ? "left" : "right";
		const char* nonWeaponHand = g_pGameCVars->vr_weapon_hand == 1 ? "left" : "right";
		const char* movementHand = g_pGameCVars->vr_movement_hand == 0 ? "left" : "right";
		const char* nonMovementHand = g_pGameCVars->vr_movement_hand == 1 ? "left" : "right";
		std::string finalBinding = binding;
		finalBinding = replace_all(finalBinding, "<weapon>", weaponHand);
		finalBinding = replace_all(finalBinding, "<!weapon>", nonWeaponHand);
		finalBinding = replace_all(finalBinding, "<movement>", movementHand);
		finalBinding = replace_all(finalBinding, "<!movement>", nonMovementHand);

		if (m_hasXYButtonsOnLeft && finalBinding.find("/user/hand/left") == 0)
		{
			size_t pos = finalBinding.size() - 2;
			if (finalBinding.substr(pos) == "/a")
				finalBinding.replace(pos, 2, "/x");
			if (finalBinding.substr(pos) == "/b")
				finalBinding.replace(pos, 2, "/y");
			pos = finalBinding.size() - strlen("/a/click");
			if (finalBinding.substr(pos) == "/a/click" || finalBinding.substr(pos) == "/a/touch")
				finalBinding.replace(pos, 2, "/x");
			if (finalBinding.substr(pos) == "/b/click" || finalBinding.substr(pos) == "/b/touch")
				finalBinding.replace(pos, 2, "/y");
		}

		XrPath bindingPath;
		XR_CheckResult(xrStringToPath(m_instance, finalBinding.c_str(), &bindingPath), "string to path");
		m_bindings.push_back({ action, bindingPath });
	}

	void SuggestBindings(const char* profile)
	{
		XrInteractionProfileSuggestedBinding suggestedBindings{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
		XR_CheckResult(xrStringToPath(m_instance, profile, &suggestedBindings.interactionProfile), "profile string to path");
		suggestedBindings.suggestedBindings = m_bindings.data();
		suggestedBindings.countSuggestedBindings = m_bindings.size();
		XR_CheckResult(xrSuggestInteractionProfileBindings(m_instance, &suggestedBindings), "suggesting bindings");
	}

private:
	XrInstance m_instance;
	std::vector<XrActionSuggestedBinding> m_bindings;
	bool m_hasXYButtonsOnLeft;
};

void OpenXRInput::Init(XrInstance instance, XrSession session, XrSpace space)
{
	m_instance = instance;
	m_session = session;
	m_trackingSpace = space;

	XrActionSetCreateInfo setCreateInfo{ XR_TYPE_ACTION_SET_CREATE_INFO };
	strcpy(setCreateInfo.actionSetName, "ingame");
	strcpy(setCreateInfo.localizedActionSetName, "Ingame");
	XR_CheckResult(xrCreateActionSet(m_instance, &setCreateInfo, &m_ingameSet), "creating ingame action set", m_instance);
	strcpy(setCreateInfo.actionSetName, "menu");
	strcpy(setCreateInfo.localizedActionSetName, "Menu");
	XR_CheckResult(xrCreateActionSet(m_instance, &setCreateInfo, &m_menuSet), "creating menu action set", m_instance);
	strcpy(setCreateInfo.actionSetName, "vehicles");
	strcpy(setCreateInfo.localizedActionSetName, "Vehicles");
	XR_CheckResult(xrCreateActionSet(m_instance, &setCreateInfo, &m_vehicleSet), "creating vehicle action set", m_instance);

	CreateInputActions();
	SuggestBindings();
	AttachActionSets();
}

void OpenXRInput::Shutdown()
{
	DestroyAction(m_jumpCrouch);
	DestroyAction(m_moveX);
	DestroyAction(m_moveY);
	DestroyAction(m_rotatePitch);
	DestroyAction(m_rotateYaw);
	for (int i = 0; i < 2; ++i)
	{
		DestroyAction(m_controller[i]);
		DestroyAction(m_grip[i]);
		DestroyAction(m_trigger[i]);
		DestroyAction(m_haptics[i]);
		m_controllerPoseValid[i] = false;
	}
	DestroyAction(m_primaryFire.handle);
	DestroyAction(m_sprint.handle);
	DestroyAction(m_reload.handle);
	DestroyAction(m_menu.handle);
	DestroyAction(m_suitMenu.handle);
	DestroyAction(m_offHandGrenadeType.handle);
	DestroyAction(m_offHandTrigger.handle);
	DestroyAction(m_gripUse.handle);
	DestroyAction(m_nightvision.handle);
	DestroyAction(m_melee.handle);
	DestroyAction(m_grenades.handle);
	DestroyAction(m_menuClick.handle);
	DestroyAction(m_menuBack.handle);
	DestroyAction(m_dropWeapon.handle);
	DestroyAction(m_vecBoost.handle);
	DestroyAction(m_vecAfterburner.handle);
	DestroyAction(m_vecAscend.handle);
	DestroyAction(m_vecSecondaryFire.handle);
	DestroyAction(m_vecHorn.handle);
	DestroyAction(m_vecLights.handle);
	DestroyAction(m_vecExit.handle);
	DestroyAction(m_vecSwitchSeatView.handle);

	xrDestroySpace(m_gripSpace[0]);
	xrDestroySpace(m_gripSpace[1]);
	xrDestroyActionSet(m_ingameSet);
	xrDestroyActionSet(m_menuSet);
	xrDestroyActionSet(m_vehicleSet);

	m_session = XR_NULL_HANDLE;
	m_instance = XR_NULL_HANDLE;
}

void OpenXRInput::Update()
{
	if (!m_session)
		return;

	std::vector<XrActiveActionSet> activeSets;
	activeSets.push_back({ m_ingameSet, XR_NULL_PATH });
	activeSets.push_back({ m_menuSet, XR_NULL_PATH });
	activeSets.push_back({ m_vehicleSet, XR_NULL_PATH });
	XrActionsSyncInfo syncInfo{ XR_TYPE_ACTIONS_SYNC_INFO };
	syncInfo.countActiveActionSets = activeSets.size();
	syncInfo.activeActionSets = activeSets.data();
	XrResult syncResult = xrSyncActions(m_session, &syncInfo);
	XR_CheckResult(syncResult, "syncing actions");

	UpdateControllerPoses();
	gVR->UpdateHandCollisions(syncResult == XR_SUCCESS ? gVR->GetLocalPlayer() : nullptr);
	UpdateGripAmount();
	if (gVR->IsWeaponMenuActive() && (syncResult != XR_SUCCESS || g_pGame->GetMenu()->IsMenuActive()
		|| g_pGame->GetMenu()->IsLoadingScreenActive() || gEnv->pSystem->IsSerializingFile()))
		gVR->UpdateWeaponAccessories(false, false, false);
	if (syncResult != XR_SUCCESS)
	{
		PauseWeaponInput();
		return;
	}

	float pointerX, pointerY;
	if ((!gVR->IsWeaponMenuActive() || g_pGame->GetMenu()->IsMenuActive())
		&& CalcControllerHudIntersection(g_pGameCVars->vr_weapon_hand, pointerX, pointerY))
	{
		m_hudMousePosSamples[m_curMouseSampleIdx].x = pointerX;
		m_hudMousePosSamples[m_curMouseSampleIdx].y = pointerY;
		m_curMouseSampleIdx = (m_curMouseSampleIdx + 1) % MOUSE_SAMPLE_COUNT;

		Vec2 smoothedMousePos (0, 0);
		for (int i = 0; i < MOUSE_SAMPLE_COUNT; ++i)
		{
			smoothedMousePos += m_hudMousePosSamples[i];
		}
		smoothedMousePos /= MOUSE_SAMPLE_COUNT;

		Vec2i windowSize = gVRRenderer->GetWindowSize();
		gEnv->pHardwareMouse->SetHardwareMouseClientPosition(smoothedMousePos.x * windowSize.x, smoothedMousePos.y * windowSize.y);
		Vec2i renderSize = gVR->GetRenderSize();
		ImGui::GetIO().AddMousePosEvent(smoothedMousePos.x * renderSize.x, smoothedMousePos.y * renderSize.y);
	}
	else
	{
		Vec2i windowSize = gVRRenderer->GetWindowSize();
		Vec2i renderSize = gVR->GetRenderSize();
		float mouseX, mouseY;
		gEnv->pHardwareMouse->GetHardwareMouseClientPosition(&mouseX, &mouseY);
		ImGui::GetIO().AddMousePosEvent(mouseX / windowSize.x * renderSize.x, mouseY / windowSize.y * renderSize.y);
	}

	if (g_pGame->GetMenu()->IsLoadingScreenActive() || gEnv->pSystem->IsSerializingFile())
	{
		PauseWeaponInput();
		return;
	}
	if (g_pGame->GetMenu()->IsMenuActive())
	{
		PauseWeaponInput(true);
		UpdateMenuActions();
		return;
	}
	if (g_pGame->GetHUD() && g_pGame->GetHUD()->GetModalHUD())
	{
		PauseWeaponInput(true);
		UpdateHUDActions();
		return;
	}
	if (g_pGame->GetIGameFramework()->IsGamePaused())
	{
		PauseWeaponInput(true);
		return;
	}

	CPlayer *pPlayer = static_cast<CPlayer *>(gEnv->pGame->GetIGameFramework()->GetClientActor());
	if (CWeapon* gun = gVR->GetMountedGun(pPlayer))
	{
		UpdateMountedActions(*pPlayer, *gun);
		return;
	}
	if (gVR->MountedGunId())
		PauseWeaponInput();
	if (pPlayer && pPlayer->GetLinkedVehicle())
	{
		if (m_weaponInputActive)
		{
			PauseWeaponInput();
			gVR->ResetGrenadeGrip();
		}
		gVR->ResetWeaponGrip();
		UpdateVehicleActions();
	}
	else
	{
		UpdateIngameActions();
	}
}

Matrix34 OpenXRInput::GetControllerTransform(int hand)
{
	hand = clamp_tpl(hand, 0, 1);
	return Matrix34(Vec3(1, 1, 1), m_controllerRot[hand], m_controllerPos[hand]);
}

Matrix34 OpenXRInput::GetControllerWeaponTransform(int hand)
{
	// Weapon bones are offset to what our grip pose is, so we need to rotate the pose a bit
	Matrix33 correction = Matrix33::CreateRotationX(-gf_PI/2) * Matrix33::CreateRotationY(-gf_PI/2);
	int dir = hand == 1 ? 1 : -1;
	Matrix33 gripAngleAdjust = Matrix33::CreateRotationX(DEG2RAD(g_pGameCVars->vr_weapon_pitch_offset)) * Matrix33::CreateRotationZ(dir * DEG2RAD(g_pGameCVars->vr_weapon_yaw_offset));
	return GetControllerTransform(hand) * gripAngleAdjust * correction;
}

Vec3 OpenXRInput::GetControllerVelocity(int hand, Vec3* angularVelocity)
{
	hand = clamp_tpl(hand, 0, 1);

	XrSpaceLocation location{ XR_TYPE_SPACE_LOCATION };
	XrSpaceVelocity velocity { XR_TYPE_SPACE_VELOCITY };
	location.next = &velocity;
	const bool valid = XR_CheckResult(xrLocateSpace(m_gripSpace[hand], m_trackingSpace,
		gXR->GetNextFrameDisplayTime(), &location), "locating grip velocity", m_instance);
	if (angularVelocity)
		*angularVelocity = valid && (velocity.velocityFlags & XR_SPACE_VELOCITY_ANGULAR_VALID_BIT)
			? OpenXRToCrysis(velocity.angularVelocity) : Vec3(ZERO);
	return valid && (velocity.velocityFlags & XR_SPACE_VELOCITY_LINEAR_VALID_BIT)
		? OpenXRToCrysis(velocity.linearVelocity) : Vec3(ZERO);
}

void OpenXRInput::EnableHandMovementForQuickMenu()
{
	m_quickMenuActive = true;
	m_quickMenuInitialHandPosition = gVR->GetControllerTransform(g_pGameCVars->vr_suit_hand).GetTranslation();
}

void OpenXRInput::DisableHandMovementForQuickMenu()
{
	m_quickMenuActive = false;
}

float OpenXRInput::GetGripAmount(int side) const
{
	return max(m_gripAmount[side], m_triggerAmount[side]);
}

void OpenXRInput::SendHapticEvent(EVRHand hand, float duration, float amplitude, float frequency)
{
	if (!g_pGameCVars->vr_haptics_enabled)
		return;

	int side = gVR->GetHandSide(hand);

	XrHapticActionInfo hapticInfo{ XR_TYPE_HAPTIC_ACTION_INFO };
	hapticInfo.action = m_haptics[side];
	hapticInfo.subactionPath = XR_NULL_PATH;
	XrHapticVibration hapticEvent{ XR_TYPE_HAPTIC_VIBRATION };
	hapticEvent.duration = 1000000000.f * duration;
	hapticEvent.amplitude = clamp(amplitude * g_pGameCVars->vr_haptics_strength, 0.f, 1.f);
	hapticEvent.frequency = frequency;

	xrApplyHapticFeedback(m_session, &hapticInfo, reinterpret_cast<XrHapticBaseHeader*>(&hapticEvent));
}

void OpenXRInput::SendHapticEvent(float duration, float amplitude, float frequency)
{
	SendHapticEvent(LEFT_HAND, duration, amplitude, frequency);
	SendHapticEvent(RIGHT_HAND, duration, amplitude, frequency);
}

void OpenXRInput::StopHaptics(EVRHand hand)
{
	int side = gVR->GetHandSide(hand);

	XrHapticActionInfo hapticInfo{ XR_TYPE_HAPTIC_ACTION_INFO };
	hapticInfo.action = m_haptics[side];
	hapticInfo.subactionPath = XR_NULL_PATH;

	xrStopHapticFeedback(m_session, &hapticInfo);
}

void OpenXRInput::StopHaptics()
{
	StopHaptics(LEFT_HAND);
	StopHaptics(RIGHT_HAND);
}

void OpenXRInput::CreateInputActions()
{
	CreateBooleanAction(m_ingameSet, m_primaryFire, "primary_fire", "Primary Fire", &g_pGameActions->attack1);
	CreateBooleanAction(m_ingameSet, m_suitMenu, "suit_menu", "Suit Menu", &g_pGameActions->defensemode, &g_pGameActions->hud_suit_menu, false, true, false, 0.15f);
	CreateBooleanAction(m_ingameSet, m_menu, "menu_toggle", "Open menu / show objectives", &g_pGameActions->xi_hud_back);
	CreateBooleanAction(m_ingameSet, m_sprint, "sprint", "Sprint", &g_pGameActions->sprint);
	CreateBooleanAction(m_ingameSet, m_reload, "reload", "Reload", &g_pGameActions->reload, &g_pGameActions->firemode);
	// Keep the OpenXR action name for existing controller bindings.
	CreateBooleanAction(m_ingameSet, m_offHandTrigger, "use", "Off-hand Trigger", nullptr);
	CreateBooleanAction(m_ingameSet, m_gripUse, "grip_use", "Grip/Use", &g_pGameActions->use);
	CreateBooleanAction(m_ingameSet, m_offHandGrenadeType, "offhand_grenade_type", "Off-hand reload or grenade type", nullptr);
	CreateBooleanAction(m_ingameSet, m_nightvision, "nightvision", "Nightvision", &g_pGameActions->hud_night_vision);
	CreateBooleanAction(m_ingameSet, m_melee, "melee", "Melee Attack", &g_pGameActions->special);
	CreateBooleanAction(m_ingameSet, m_grenades, "grenades", "Switch and throw grenades", &g_pGameActions->handgrenade, &g_pGameActions->grenade);

	CreateBooleanAction(m_menuSet, m_menuClick, "click", "Menu Click", &g_pGameActions->hud_mouseclick);
	CreateBooleanAction(m_menuSet, m_menuBack, "back", "Menu Back", nullptr);
	CreateBooleanAction(m_menuSet, m_dropWeapon, "drop_weapon", "Drop Weapon", &g_pGameActions->drop);

	CreateBooleanAction(m_vehicleSet, m_vecBoost, "vec_boost", "Vehicle Boost", &g_pGameActions->v_boost);
	CreateBooleanAction(m_vehicleSet, m_vecAfterburner, "vec_afterburner", "Vehicle Afterburner", &g_pGameActions->v_afterburner);
	CreateBooleanAction(m_vehicleSet, m_vecAscend, "vec_ascend", "Vehicle (VTOL) Ascend", &g_pGameActions->v_moveup);
	CreateBooleanAction(m_vehicleSet, m_vecSecondaryFire, "vec_secondary_fire", "Vehicle Secondary Fire", &g_pGameActions->zoom);
	CreateBooleanAction(m_vehicleSet, m_vecExit, "vec_exit", "Exit vehicle", &g_pGameActions->use, nullptr, false, false, true);
	CreateBooleanAction(m_vehicleSet, m_vecHorn, "vec_horn", "Vehicle horn", &g_pGameActions->v_horn);
	CreateBooleanAction(m_vehicleSet, m_vecLights, "vec_lights", "Vehicle lights", &g_pGameActions->v_lights);
	CreateBooleanAction(m_vehicleSet, m_vecSwitchSeatView, "vec_switch", "Switch vehicle seat / view", &g_pGameActions->v_changeseat, &g_pGameActions->v_changeview, false, false);

	XrActionCreateInfo createInfo{ XR_TYPE_ACTION_CREATE_INFO };
	createInfo.actionType = XR_ACTION_TYPE_POSE_INPUT;
	strcpy(createInfo.actionName, "left_controller");
	strcpy(createInfo.localizedActionName, "Left Controller");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_controller[0]), "creating controller pose action");
	strcpy(createInfo.actionName, "right_controller");
	strcpy(createInfo.localizedActionName, "Right Controller");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_controller[1]), "creating controller pose action");

	XrActionSpaceCreateInfo spaceCreateInfo{ XR_TYPE_ACTION_SPACE_CREATE_INFO };
	spaceCreateInfo.action = m_controller[0];
	spaceCreateInfo.subactionPath = XR_NULL_PATH;
	spaceCreateInfo.poseInActionSpace.orientation.w = 1;
	XR_CheckResult(xrCreateActionSpace(m_session, &spaceCreateInfo, &m_gripSpace[0]), "creating controller tracking space", m_instance);
	spaceCreateInfo.action = m_controller[1];
	XR_CheckResult(xrCreateActionSpace(m_session, &spaceCreateInfo, &m_gripSpace[1]), "creating controller tracking space", m_instance);

	createInfo.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
	strcpy(createInfo.actionName, "move_x");
	strcpy(createInfo.localizedActionName, "Move X");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_moveX), "creating movement action");
	strcpy(createInfo.actionName, "move_y");
	strcpy(createInfo.localizedActionName, "Move Y");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_moveY), "creating movement action");
	strcpy(createInfo.actionName, "rotate_yaw");
	strcpy(createInfo.localizedActionName, "Rotate Yaw");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_rotateYaw), "creating movement action");
	strcpy(createInfo.actionName, "rotate_pitch");
	strcpy(createInfo.localizedActionName, "Rotate Pitch");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_rotatePitch), "creating movement action");
	strcpy(createInfo.actionName, "jump_crouch");
	strcpy(createInfo.localizedActionName, "Jump / Crouch / Prone");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_jumpCrouch), "creating movement action");

	strcpy(createInfo.actionName, "lgrip");
	strcpy(createInfo.localizedActionName, "Left Grip");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_grip[0]), "creating movement action");
	strcpy(createInfo.actionName, "ltrigger");
	strcpy(createInfo.localizedActionName, "Left Trigger");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_trigger[0]), "creating movement action");
	strcpy(createInfo.actionName, "rgrip");
	strcpy(createInfo.localizedActionName, "Right Grip");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_grip[1]), "creating movement action");
	strcpy(createInfo.actionName, "rtrigger");
	strcpy(createInfo.localizedActionName, "Right Trigger");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_trigger[1]), "creating movement action");

	createInfo.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT;
	strcpy(createInfo.actionName, "lhaptics");
	strcpy(createInfo.localizedActionName, "Left Haptics");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_haptics[0]), "creating haptics output action");
	strcpy(createInfo.actionName, "rhaptics");
	strcpy(createInfo.localizedActionName, "Right Haptics");
	XR_CheckResult(xrCreateAction(m_ingameSet, &createInfo, &m_haptics[1]), "creating haptics output action");
}

void OpenXRInput::SuggestBindings()
{
	SuggestedProfileBinding touch(m_instance, true);
	touch.AddBinding(m_primaryFire.handle, "/user/hand/<weapon>/input/trigger/value");
	touch.AddBinding(m_controller[0], "/user/hand/left/input/grip/pose");
	touch.AddBinding(m_controller[1], "/user/hand/right/input/grip/pose");
	touch.AddBinding(m_moveX, "/user/hand/<movement>/input/thumbstick/x");
	touch.AddBinding(m_moveY, "/user/hand/<movement>/input/thumbstick/y");
	touch.AddBinding(m_rotateYaw, "/user/hand/<!movement>/input/thumbstick/x");
	touch.AddBinding(m_jumpCrouch, "/user/hand/<!movement>/input/thumbstick/y");
	touch.AddBinding(m_rotatePitch, "/user/hand/<!movement>/input/thumbstick/y");
	touch.AddBinding(m_sprint.handle, "/user/hand/<movement>/input/thumbstick/click");
	touch.AddBinding(m_menu.handle, "/user/hand/<!weapon>/input/b/click");
	touch.AddBinding(m_reload.handle, "/user/hand/<weapon>/input/a/click");
	touch.AddBinding(m_suitMenu.handle, "/user/hand/<!movement>/input/thumbstick/click");
	touch.AddBinding(m_offHandTrigger.handle, "/user/hand/<!weapon>/input/trigger/value");
	touch.AddBinding(m_gripUse.handle, "/user/hand/<!weapon>/input/squeeze/value");
	touch.AddBinding(m_offHandGrenadeType.handle, "/user/hand/<!weapon>/input/a/click");
	touch.AddBinding(m_grenades.handle, "/user/hand/<weapon>/input/b/click");
	touch.AddBinding(m_menuClick.handle, "/user/hand/<weapon>/input/trigger/value");
	touch.AddBinding(m_menuClick.handle, "/user/hand/<weapon>/input/a/click");
	touch.AddBinding(m_menuBack.handle, "/user/hand/<weapon>/input/b/click");
	touch.AddBinding(m_dropWeapon.handle, "/user/hand/<movement>/input/a/click");
	touch.AddBinding(m_vecBoost.handle, "/user/hand/<movement>/input/squeeze/value");
	touch.AddBinding(m_vecAscend.handle, "/user/hand/<!movement>/input/a/click");
	touch.AddBinding(m_vecSwitchSeatView.handle, "/user/hand/<!movement>/input/b/click");
	touch.AddBinding(m_vecAfterburner.handle, "/user/hand/<movement>/input/squeeze/value");
	touch.AddBinding(m_vecSecondaryFire.handle, "/user/hand/<!weapon>/input/trigger/value");
	touch.AddBinding(m_vecHorn.handle, "/user/hand/<!movement>/input/thumbstick/click");
	touch.AddBinding(m_vecLights.handle, "/user/hand/<movement>/input/thumbstick/click");
	touch.AddBinding(m_vecExit.handle, "/user/hand/<movement>/input/a/click");
	touch.AddBinding(m_grip[0], "/user/hand/left/input/squeeze/value");
	touch.AddBinding(m_grip[1], "/user/hand/right/input/squeeze/value");
	touch.AddBinding(m_trigger[0], "/user/hand/left/input/trigger/value");
	touch.AddBinding(m_trigger[1], "/user/hand/right/input/trigger/value");
	touch.AddBinding(m_haptics[0], "/user/hand/left/output/haptic");
	touch.AddBinding(m_haptics[1], "/user/hand/right/output/haptic");
	touch.SuggestBindings("/interaction_profiles/oculus/touch_controller");
	if (gXR->HasReverbG2BindingsExtension())
		touch.SuggestBindings("/interaction_profiles/hp/mixed_reality_controller");

	SuggestedProfileBinding knuckles(m_instance, false);
	knuckles.AddBinding(m_primaryFire.handle, "/user/hand/<weapon>/input/trigger/value");
	knuckles.AddBinding(m_controller[0], "/user/hand/left/input/grip/pose");
	knuckles.AddBinding(m_controller[1], "/user/hand/right/input/grip/pose");
	knuckles.AddBinding(m_moveX, "/user/hand/<movement>/input/thumbstick/x");
	knuckles.AddBinding(m_moveY, "/user/hand/<movement>/input/thumbstick/y");
	knuckles.AddBinding(m_rotateYaw, "/user/hand/<!movement>/input/thumbstick/x");
	knuckles.AddBinding(m_jumpCrouch, "/user/hand/<!movement>/input/thumbstick/y");
	knuckles.AddBinding(m_rotatePitch, "/user/hand/<!movement>/input/thumbstick/y");
	knuckles.AddBinding(m_sprint.handle, "/user/hand/<movement>/input/thumbstick/click");
	knuckles.AddBinding(m_menu.handle, "/user/hand/<!weapon>/input/b/click");
	knuckles.AddBinding(m_reload.handle, "/user/hand/<weapon>/input/a/click");
	knuckles.AddBinding(m_suitMenu.handle, "/user/hand/<weapon>/input/trackpad/force");
	knuckles.AddBinding(m_offHandTrigger.handle, "/user/hand/<!weapon>/input/trigger/value");
	knuckles.AddBinding(m_gripUse.handle, "/user/hand/<!weapon>/input/squeeze/force");
	knuckles.AddBinding(m_offHandGrenadeType.handle, "/user/hand/<!weapon>/input/a/click");
	knuckles.AddBinding(m_grenades.handle, "/user/hand/<weapon>/input/b/click");
	knuckles.AddBinding(m_melee.handle, "/user/hand/<weapon>/input/thumbstick/click");
	knuckles.AddBinding(m_menuClick.handle, "/user/hand/<weapon>/input/trigger/value");
	knuckles.AddBinding(m_menuClick.handle, "/user/hand/<weapon>/input/a/click");
	knuckles.AddBinding(m_menuBack.handle, "/user/hand/<weapon>/input/b/click");
	knuckles.AddBinding(m_dropWeapon.handle, "/user/hand/<!weapon>/input/a/click");
	knuckles.AddBinding(m_vecBoost.handle, "/user/hand/<movement>/input/squeeze/force");
	knuckles.AddBinding(m_vecAscend.handle, "/user/hand/<!movement>/input/a/click");
	knuckles.AddBinding(m_vecSwitchSeatView.handle, "/user/hand/<!movement>/input/b/click");
	knuckles.AddBinding(m_vecAfterburner.handle, "/user/hand/<movement>/input/squeeze/force");
	knuckles.AddBinding(m_vecSecondaryFire.handle, "/user/hand/<!weapon>/input/trigger/value");
	knuckles.AddBinding(m_vecHorn.handle, "/user/hand/<!movement>/input/thumbstick/click");
	knuckles.AddBinding(m_vecLights.handle, "/user/hand/<movement>/input/thumbstick/click");
	knuckles.AddBinding(m_vecExit.handle, "/user/hand/<movement>/input/a/click");
	knuckles.AddBinding(m_grip[0], "/user/hand/left/input/squeeze/value");
	knuckles.AddBinding(m_grip[1], "/user/hand/right/input/squeeze/value");
	knuckles.AddBinding(m_trigger[0], "/user/hand/left/input/trigger/value");
	knuckles.AddBinding(m_trigger[1], "/user/hand/right/input/trigger/value");
	knuckles.AddBinding(m_haptics[0], "/user/hand/left/output/haptic");
	knuckles.AddBinding(m_haptics[1], "/user/hand/right/output/haptic");
	knuckles.SuggestBindings("/interaction_profiles/valve/index_controller");

	if (gXR->HasSteamFrameBindingsExtension())
	{
		SuggestedProfileBinding frame(m_instance, false);
		frame.AddBinding(m_primaryFire.handle, "/user/hand/<weapon>/input/trigger/value");
		frame.AddBinding(m_controller[0], "/user/hand/left/input/grip/pose");
		frame.AddBinding(m_controller[1], "/user/hand/right/input/grip/pose");
		frame.AddBinding(m_moveX, "/user/hand/<movement>/input/thumbstick/x");
		frame.AddBinding(m_moveY, "/user/hand/<movement>/input/thumbstick/y");
		frame.AddBinding(m_rotateYaw, "/user/hand/<!movement>/input/thumbstick/x");
		frame.AddBinding(m_jumpCrouch, "/user/hand/<!movement>/input/thumbstick/y");
		frame.AddBinding(m_rotatePitch, "/user/hand/<!movement>/input/thumbstick/y");
		frame.AddBinding(m_sprint.handle, "/user/hand/<movement>/input/thumbstick/click");
		frame.AddBinding(m_menu.handle, "/user/hand/<!weapon>/input/b/click");
		frame.AddBinding(m_reload.handle, "/user/hand/<weapon>/input/a/click");
		frame.AddBinding(m_suitMenu.handle, "/user/hand/<weapon>/input/trackpad/force");
		frame.AddBinding(m_offHandTrigger.handle, "/user/hand/<!weapon>/input/trigger/value");
		frame.AddBinding(m_gripUse.handle, "/user/hand/<!weapon>/input/squeeze/force");
		frame.AddBinding(m_offHandGrenadeType.handle, "/user/hand/<!weapon>/input/a/click");
		frame.AddBinding(m_grenades.handle, "/user/hand/<weapon>/input/b/click");
		frame.AddBinding(m_melee.handle, "/user/hand/<weapon>/input/thumbstick/click");
		frame.AddBinding(m_menuClick.handle, "/user/hand/<weapon>/input/trigger/value");
		frame.AddBinding(m_menuClick.handle, "/user/hand/<weapon>/input/a/click");
		frame.AddBinding(m_menuBack.handle, "/user/hand/<weapon>/input/b/click");
		frame.AddBinding(m_dropWeapon.handle, "/user/hand/<!weapon>/input/a/click");
		frame.AddBinding(m_vecBoost.handle, "/user/hand/<movement>/input/squeeze/force");
		frame.AddBinding(m_vecAscend.handle, "/user/hand/<!movement>/input/a/click");
		frame.AddBinding(m_vecSwitchSeatView.handle, "/user/hand/<!movement>/input/b/click");
		frame.AddBinding(m_vecAfterburner.handle, "/user/hand/<movement>/input/squeeze/force");
		frame.AddBinding(m_vecSecondaryFire.handle, "/user/hand/<!weapon>/input/trigger/value");
		frame.AddBinding(m_vecHorn.handle, "/user/hand/<!movement>/input/thumbstick/click");
		frame.AddBinding(m_vecLights.handle, "/user/hand/<movement>/input/thumbstick/click");
		frame.AddBinding(m_vecExit.handle, "/user/hand/<movement>/input/a/click");
		frame.AddBinding(m_grip[0], "/user/hand/left/input/squeeze/value");
		frame.AddBinding(m_grip[1], "/user/hand/right/input/squeeze/value");
		frame.AddBinding(m_trigger[0], "/user/hand/left/input/trigger/value");
		frame.AddBinding(m_trigger[1], "/user/hand/right/input/trigger/value");
		frame.AddBinding(m_haptics[0], "/user/hand/left/output/haptic");
		frame.AddBinding(m_haptics[1], "/user/hand/right/output/haptic");
		frame.SuggestBindings("/interaction_profiles/valve/frame_controller_valve");
	}
}

void OpenXRInput::AttachActionSets()
{
	XrSessionActionSetsAttachInfo attachInfo{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
	std::vector<XrActionSet> actionSets;
	actionSets.push_back(m_ingameSet);
	actionSets.push_back(m_menuSet);
	actionSets.push_back(m_vehicleSet);
	attachInfo.actionSets = actionSets.data();
	attachInfo.countActionSets = actionSets.size();
	XR_CheckResult(xrAttachSessionActionSets(m_session, &attachInfo), "attaching action set", m_instance);
}


void OpenXRInput::CreateBooleanAction(XrActionSet actionSet, BooleanAction& action, const char* name,
                                      const char* description, ActionId* onPress, ActionId* onLongPress, bool sendRelease, bool sendLongRelease, bool pressOnRelease, float longPressActivationTime)
{
	if (action.handle)
	{
		xrDestroyAction(action.handle);
	}

	XrActionCreateInfo createInfo{ XR_TYPE_ACTION_CREATE_INFO };
	createInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
	strcpy(createInfo.actionName, name);
	strcpy(createInfo.localizedActionName, description);
	XR_CheckResult(xrCreateAction(actionSet, &createInfo, &action.handle), "creating boolean action");

	action.onPress = onPress;
	action.onLongPress = onLongPress;
	action.sendRelease = sendRelease;
	action.sendLongRelease = sendLongRelease;
	action.pressOnRelease = pressOnRelease;
	action.longPressActivationTime = longPressActivationTime;
	action.longPressActive = false;
}

void OpenXRInput::UpdateMeleeAttacks()
{
	CPlayer* player = gVR->GetLocalPlayer();
	CWeapon* current = player ? player->GetWeapon(player->GetCurrentItemId()) : nullptr;
	if (!current || !gXR->ArePosesValid())
	{
		m_meleeSwingSpent[0] = m_meleeSwingSpent[1] = false;
		return;
	}

	const bool fists = current->GetEntity()->GetClass() == CItem::sFistsClass;
	const bool pistols = gVR->UsesIndependentPistolGrip(*current);
	const int main = gVR->GetHandSide(WEAPON_HAND);
	const Vec3 hmdForward = gXR->GetHmdTransform().GetColumn(1);
	const float threshold = g_pGameCVars->vr_melee_trigger_velocity;
	for (int side = 0; side < 2; ++side)
	{
		// A supported gun swings with its handle. Moving the fore-end or pump alone isn't a strike.
		CWeapon* weapon = pistols ? gVR->GetHeldPistol(side) : current;
		const bool gripping = fists ? gVR->GetFistGripAmount(side) >= 0.6f : GetGripAmount(side) >= 0.95f;
		if (!weapon || !gripping || !HasControllerPose(side) || gVR->IsHoldingGrenade(side)
			|| (!fists && !pistols && (side != main || !gVR->IsMainHandGrippingWeapon()))
			|| gVR->IsWeaponHeldOnlyByOffHand(weapon->GetEntityId()) || gVR->IsReloadingByHand(weapon->GetEntityId()))
		{
			m_meleeSwingSpent[side] = false;
			continue;
		}

		const Vec3 velocity = GetControllerVelocity(side);
		const float forward = velocity.Dot(hmdForward);
		const float speed = velocity.GetLength();
		if (forward <= 0.f || speed < threshold * 0.5f)
			m_meleeSwingSpent[side] = false;
		if (m_meleeSwingSpent[side] || speed <= threshold || forward <= 0.7f
			|| weapon->IsBusy() || weapon->IsReloading())
			continue;

		if (weapon->TryMeleeAttack(side))
		{
			m_meleeSwingSpent[side] = true;
			SendHapticEvent(side == 0 ? LEFT_HAND : RIGHT_HAND, 0.15f, 0.6f);
			gHaptics->TriggerBHapticsEffect(side == 0 ? "punch_l_vest" : "punch_r_vest", 0.6f);
		}
	}
}

void OpenXRInput::UpdateIngameActions()
{
	CPlayer* player = gVR->GetLocalPlayer();
	int main = gVR->GetHandSide(WEAPON_HAND);
	int off = gVR->GetHandSide(OFF_HAND);
	bool gripDown[2];
	bool gripPressed[2];
	bool grenadeGripPressed[2];
	bool grenadeOccupied[2];
	for (int side = 0; side < 2; ++side)
	{
		gripDown[side] = m_gripDown[side] && !m_gripReleasedWhilePaused[side];
		gripPressed[side] = m_weaponInputActive && m_gripPressed[side] && HasControllerPose(side);
		grenadeGripPressed[side] = gripPressed[side] && !m_weaponTriggerCaptured[side];
		grenadeOccupied[side] = gVR->IsHoldingGrenade(side);
	}
	gVR->UpdateGrenadeGrip(player, gripDown, grenadeGripPressed, m_triggerDown);
	for (int side = 0; side < 2; ++side)
		grenadeOccupied[side] |= gVR->IsHoldingGrenade(side);

	bool mainGripDown = gripDown[main] && !grenadeOccupied[main];
	bool offGripDown = gripDown[off] && !grenadeOccupied[off];
	if (!mainGripDown && gVR->IsMainHandGrippingWeapon())
	{
		m_primaryFireActive = false;
		m_primaryFireReady = false;
		m_reload.timePressed = -1;
		m_reload.longPressActive = false;
	}
	gVR->UpdateWeaponGrip(player, mainGripDown, offGripDown,
		gripPressed[main] && !grenadeOccupied[main], gripPressed[off] && !grenadeOccupied[off]);
	gVR->UpdateWeaponInertia(player);
	const XrActionStateBoolean mainTrigger = ReadBooleanAction(m_primaryFire);
	const XrActionStateBoolean offTrigger = ReadBooleanAction(m_offHandTrigger);
	const XrActionStateBoolean* triggers[2];
	triggers[main] = &mainTrigger;
	triggers[off] = &offTrigger;
	bool triggerDown[2], triggerPressed[2], triggerValid[2], triggerConsumed[2];
	for (int side = 0; side < 2; ++side)
	{
		const auto& trigger = *triggers[side];
		triggerValid[side] = HasControllerPose(side) && trigger.isActive;
		triggerDown[side] = triggerValid[side] && trigger.currentState;
		triggerPressed[side] = m_weaponInputActive && triggerDown[side] && trigger.changedSinceLastSync
			&& !m_weaponTriggerCaptured[side];
	}
	const int dialHand = gVR->UpdateScopeDial(player, triggerDown, triggerPressed, triggerValid);
	if (dialHand >= 0)
		triggerPressed[dialHand] = false;
	gVR->UpdateManualReload(player, triggerDown, triggerPressed, triggerValid);
	// The shotgun pump and stabilization both need the same support trigger state.
	const int stabilizingHand = gVR->UpdateWeaponStabilization(triggerDown);
	for (int side = 0; side < 2; ++side)
	{
		// Consume the matching release even if the player lets go of the grip first.
		m_weaponTriggerCaptured[side] |= side == dialHand || gVR->IsManualReloadHand(side)
			|| (side == stabilizingHand && triggers[side]->changedSinceLastSync);
		triggerConsumed[side] = m_weaponTriggerCaptured[side];
		if (triggerValid[side] && !triggerDown[side])
			m_weaponTriggerCaptured[side] = false;
	}
	if (!m_weaponInputActive)
		m_primaryFireReady = false;
	m_weaponInputActive = player != nullptr;
	m_gripReleasedWhilePaused[main] = m_gripReleasedWhilePaused[off] = false;

	UpdatePlayerMovement();
	UpdateWeaponScopes();
	UpdateMeleeAttacks();
	UpdateBooleanAction(m_sprint);
	UpdateBooleanAction(m_menu);
	UpdateBooleanAction(m_suitMenu);
	bool offHandOnly = player && gVR->IsWeaponHeldOnlyByOffHand(player->GetCurrentItemId());
	CWeapon* const mainPistol = gVR->GetHeldPistol(main);
	CWeapon* const offPistol = gVR->GetHeldPistol(off);
	CWeapon* currentWeapon = player ? player->GetWeapon(player->GetCurrentItemId()) : nullptr;
	const bool manualReload = currentWeapon && currentWeapon->UsesVRManualReload();
	if (!UpdateGrenadeTypeButton(m_reload, main, grenadeOccupied[main]) && (!offHandOnly || manualReload) && !mainPistol)
		UpdateBooleanAction(m_reload, gVR->CanCycleWeaponSlot());
	UpdateGrenadeTypeButton(m_offHandGrenadeType, off, grenadeOccupied[off]);
	if (triggerConsumed[main])
		ReleasePistolTrigger(main);
	else
		UpdatePistolInput(main, mainPistol, m_reload);
	if (triggerConsumed[off])
		ReleasePistolTrigger(off);
	else
		UpdatePistolInput(off, offPistol, m_offHandGrenadeType);
	IEntityClass* currentClass = currentWeapon ? currentWeapon->GetEntity()->GetClass() : nullptr;
	const int pistolSupportHand = gVR->GetPistolSupportHand();
	bool mainHandEmpty = player && !mainPistol && pistolSupportHand != main
		&& !gVR->IsMainHandGrippingWeapon() && !grenadeOccupied[main]
		&& (!player->GetCurrentItemId() || offHandOnly || currentClass == CItem::sFistsClass
			|| currentClass == CItem::sOffHandClass || currentClass == CItem::sBinocularsClass);
	const SPlayerStats* stats = player ? static_cast<const SPlayerStats*>(player->GetActorStats()) : nullptr;
	bool canUseNearHead = player && stats && player->IsClient() && player->GetHealth() > 0
		&& !player->GetSpectatorMode() && !player->GetLinkedVehicle() && !stats->mountedWeaponID
		&& !stats->isFrozen.Value() && !stats->isOnLadder && !stats->isStandingUp
		&& player->GetGameObject()->GetAspectProfile(eEA_Physics) != eAP_Sleep;
	if (canUseNearHead && mainHandEmpty && !triggerConsumed[main] && !m_primaryFireActive && mainTrigger.isActive
		&& mainTrigger.changedSinceLastSync && mainTrigger.currentState
		&& HasControllerPose(main) && gVR->IsHandNearHead(WEAPON_HAND))
	{
		m_binocularTriggerCaptured = true;
		ReleasePrimaryFire();
		if (IPlayerInput* input = player->GetPlayerInput())
			input->OnAction(g_pGameActions->xi_binoculars,
				gVRRenderer->AreBinocularsActive() ? eAAM_OnRelease : eAAM_OnPress, 1.f);
	}
	if (!mainTrigger.isActive || !mainTrigger.currentState)
		m_binocularTriggerCaptured = false;
	UpdatePrimaryFire(!mainPistol && !offPistol && !offHandOnly && !grenadeOccupied[main]
		&& !m_binocularTriggerCaptured && (!triggerConsumed[main] || (triggerValid[main] && !triggerDown[main]))
		&& (!manualReload || (triggerValid[main] && gVR->IsMainHandGrippingWeapon() && !gVR->IsVRBoltHeld())));
	if (!offPistol && pistolSupportHand != off && !grenadeOccupied[off] && !triggerConsumed[off])
	{
		if (canUseNearHead && triggerPressed[off] && gVR->IsHandNearHead(OFF_HAND))
			SAFE_HUD_FUNC(OnAction(g_pGameActions->hud_night_vision, eAAM_OnPress, 1.f));
		if (!gVR->IsOffHandGrabbingWeapon())
			UpdateBooleanAction(m_gripUse);
	}
	UpdateBooleanAction(m_nightvision);
	if (!mainPistol && !offPistol && !offHandOnly && !grenadeOccupied[main])
		UpdateBooleanAction(m_melee);
	if (gEnv->bMultiplayer)
		UpdateBooleanAction(m_grenades);
	if (!triggerConsumed[main])
		UpdateBooleanAction(m_menuClick);
}

int OpenXRInput::PollSnapTurn(float yaw)
{
	const int previous = m_snapTurnState;
	if (yaw <= -0.75f)
		m_snapTurnState = -1;
	else if (yaw >= 0.75f)
		m_snapTurnState = 1;
	else if (fabsf(yaw) <= 0.25f)
		m_snapTurnState = 0;
	return previous != m_snapTurnState ? m_snapTurnState : 0;
}

void OpenXRInput::UpdateMountedActions(CPlayer& player, CWeapon& gun)
{
	IPlayerInput* input = player.GetPlayerInput();
	if (!input)
	{
		PauseWeaponInput();
		return;
	}
	const bool vehicle = player.GetLinkedVehicle() != nullptr;
	const bool entering = gVR->MountedGunId() != gun.GetEntityId();
	if (entering)
	{
		PauseWeaponInput();
		gVR->ResetGrenadeGrip();
		gVR->ResetWeaponGrip();
		// Clear persistent axes from the previous seat or on-foot movement.
		input->OnAction(vehicle ? g_pGameActions->xi_v_rotateyaw : g_pGameActions->xi_rotateyaw, eAAM_Always, 0.f);
		input->OnAction(vehicle ? g_pGameActions->xi_v_rotatepitch : g_pGameActions->xi_rotatepitch, eAAM_Always, 0.f);
		if (!vehicle)
		{
			input->OnAction(g_pGameActions->xi_movex, eAAM_Always, 0.f);
			input->OnAction(g_pGameActions->xi_movey, eAAM_Always, 0.f);
		}
	}

	XrActionStateGetInfo info{ XR_TYPE_ACTION_STATE_GET_INFO };
	info.action = m_rotateYaw;
	XrActionStateFloat stick{ XR_TYPE_ACTION_STATE_FLOAT };
	xrGetActionStateFloat(m_session, &info, &stick);
	const float yaw = stick.isActive ? stick.currentState : 0.f;
	float turn = 0.f;
	if (g_pGameCVars->vr_turn_mode)
	{
		const int step = PollSnapTurn(yaw);
		if (!entering)
			turn = -step * DEG2RAD(15.f * g_pGameCVars->vr_turn_mode);
	}
	else if (fabsf(yaw) >= g_pGameCVars->vr_controller_stick_zone_cutoff)
	{
		const float dt = min(0.1f, gEnv->pTimer->GetFrameTime());
		turn = vehicle ? -yaw * DEG2RAD(gVR->MountedVehicleTurnSpeed()) * dt
			: CPlayerInput::SmoothTurnYaw(yaw, dt);
	}

	const auto support = ReadBooleanAction(m_offHandTrigger);
	gVR->UpdateMountedGun(player, gun, m_gripDown, m_gripPressed, support.isActive && support.currentState, turn);
	// Release the old seat's fire action before switching its weapon owner.
	const bool leaving = vehicle && (ReadBooleanAction(m_vecExit).currentState || ReadBooleanAction(m_vecSwitchSeatView).currentState);
	if (!vehicle)
	{
		// B/Y on the firing hand is only used for grenades in multiplayer.
		const auto exit = ReadBooleanAction(m_grenades);
		if (exit.isActive && exit.changedSinceLastSync && exit.currentState)
		{
			PauseWeaponInput();
			gun.StopUse(player.GetEntityId());
			return;
		}
	}
	UpdatePrimaryFire(!leaving && gVR->HasMountedGrip(gVR->GetHandSide(WEAPON_HAND)));
	UpdateBooleanAction(m_menu);
	if (vehicle)
	{
		UpdateBooleanAction(m_vecExit);
		UpdateBooleanAction(m_vecSwitchSeatView);
	}
}

void OpenXRInput::UpdateVehicleActions()
{
	UpdatePlayerMovement();
	UpdateBooleanAction(m_menu);
	UpdatePrimaryFire(true);
	UpdateBooleanAction(m_menuClick);
	UpdateBooleanAction(m_vecBoost);
	UpdateBooleanAction(m_vecAfterburner);
	UpdateBooleanAction(m_vecSecondaryFire);
	UpdateBooleanAction(m_vecExit);
	UpdateBooleanAction(m_vecSwitchSeatView);
	UpdateBooleanAction(m_vecHorn);
	UpdateBooleanAction(m_vecLights);
	UpdateBooleanAction(m_vecAscend);
}

void OpenXRInput::UpdateMenuActions()
{
	UpdateBooleanActionForMenu(m_menuClick, eDI_XI, eKI_XI_A);
	UpdateBooleanActionForMenu(m_menuBack, eDI_XI, eKI_XI_B);
	UpdateBooleanActionForMenu(m_menu, eDI_Keyboard, eKI_Escape);
	// this is needed to potentially debounce the suit menu and not have it active in the background still
	UpdateBooleanAction(m_suitMenu);

	XrActionStateFloat state{ XR_TYPE_ACTION_STATE_FLOAT };
	XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
	getInfo.subactionPath = XR_NULL_PATH;
	getInfo.action = m_rotatePitch;
	xrGetActionStateFloat(m_session, &getInfo, &state);
	float pitch = state.isActive ? state.currentState : 0;
	ImGui::GetIO().AddMouseWheelEvent(0, pitch * .25f);
}

void OpenXRInput::UpdateHUDActions()
{
	const bool weaponMenu = gVR->IsWeaponMenuActive();
	UpdatePlayerMovement();
	UpdateBooleanAction(m_menu);
	UpdateBooleanAction(m_suitMenu);
	if (gVR->IsWeaponMenuActive())
	{
		const int side = gVR->GetWeaponMenuHand();
		const auto trigger = ReadBooleanAction(side == g_pGameCVars->vr_weapon_hand ? m_primaryFire : m_offHandTrigger);
		const bool visible = !gEnv->pConsole->IsOpened() && !g_pGame->GetIGameFramework()->IsGamePaused();
		const bool inputValid = trigger.isActive && HasControllerPose(0) && HasControllerPose(1);
		gVR->UpdateWeaponAccessories(visible, inputValid, trigger.currentState);
		return;
	}
	if (weaponMenu)
		return;
	UpdateBooleanAction(m_menuClick);
	if (m_quickMenuActive)
	{
		UpdateBooleanAction(m_dropWeapon);
	}
}

void OpenXRInput::UpdatePlayerMovement()
{
	CPlayer *pPlayer = static_cast<CPlayer *>(gEnv->pGame->GetIGameFramework()->GetClientActor());
	if (!pPlayer)
		return;
	IPlayerInput* input = pPlayer->GetPlayerInput();
	if (!input)
		return;

	bool inVehicle = pPlayer->GetLinkedVehicle() != nullptr;
	bool inHud = g_pGame->GetHUD() && g_pGame->GetHUD()->GetModalHUD() != nullptr;
	bool usingMountedGun = pPlayer->GetActorStats()->mountedWeaponID != 0;
	bool rendering2D = !gVRRenderer->ShouldRenderVR();
	bool usingBinoculars = gVRRenderer->AreBinocularsActive();
	CWeapon* weapon = pPlayer->GetWeapon(pPlayer->GetCurrentItemId());
	bool usingWeaponZoom = weapon && weapon->IsZoomed();
	bool isZoomed = usingBinoculars || usingWeaponZoom;

	XrActionStateFloat state{ XR_TYPE_ACTION_STATE_FLOAT };
	XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
	getInfo.subactionPath = XR_NULL_PATH;

	getInfo.action = m_moveX;
	xrGetActionStateFloat(m_session, &getInfo, &state);
	if (state.isActive)
	{
		input->OnAction(inVehicle ? g_pGameActions->xi_v_movex : g_pGameActions->xi_movex, eAAM_Always, state.currentState);
	}

	getInfo.action = m_moveY;
	xrGetActionStateFloat(m_session, &getInfo, &state);
	if (state.isActive)
	{
		input->OnAction(inVehicle ? g_pGameActions->xi_v_movey : g_pGameActions->xi_movey, eAAM_Always, state.currentState);
	}

	getInfo.action = m_jumpCrouch;
	xrGetActionStateFloat(m_session, &getInfo, &state);
	float jumpCrouch = state.isActive ? state.currentState : 0;

	getInfo.action = m_rotateYaw;
	xrGetActionStateFloat(m_session, &getInfo, &state);
	float yaw = state.isActive ? state.currentState : 0;

	getInfo.action = m_rotatePitch;
	xrGetActionStateFloat(m_session, &getInfo, &state);
	float pitch = state.isActive ? state.currentState : 0;

	if (inVehicle)
	{
		input->OnAction(g_pGameActions->xi_v_rotatepitch, eAAM_Always, pitch * (g_pGameCVars->vr_vehicle_invert_y ? -1 : 1));
		input->OnAction(g_pGameActions->xi_v_rotateyaw, eAAM_Always, yaw);
		return;
	}

	if (inHud || usingMountedGun || (rendering2D && !isZoomed))
	{
		if (m_quickMenuActive)
		{
			// we are using movement of the main controller for the menu input, instead
			Vec3 movementDiff = gVR->GetControllerTransform(g_pGameCVars->vr_suit_hand).GetTranslation() - m_quickMenuInitialHandPosition;
			Ang3 hmdAngles = Ang3(gVR->GetHMDQuat());
			Vec3 hmdRight = Matrix33::CreateRotationZ(hmdAngles.z).GetColumn0();
			Vec3 up = Vec3(0, 0, 1);

			const float MaxMove = 0.02f;
			yaw = clamp(movementDiff.Dot(hmdRight) / MaxMove, -1.f, 1.f);
			pitch = clamp(movementDiff.Dot(up) / MaxMove, -1.f, 1.f);

			SAFE_HUD_FUNC(OnAction(g_pGameActions->xi_rotatepitch, eAAM_Always, pitch));
			SAFE_HUD_FUNC(OnAction(g_pGameActions->xi_rotateyaw, eAAM_Always, yaw));
			return;
		}

		input->OnAction(g_pGameActions->xi_rotatepitch, eAAM_Always, pitch * (g_pGameCVars->vr_vehicle_invert_y ? -1 : 1));
		input->OnAction(g_pGameActions->xi_rotateyaw, eAAM_Always, yaw);
		return;
	}

	if (g_pGameCVars->vr_turn_mode == 0)
	{
		if (fabsf(yaw) >= g_pGameCVars->vr_controller_stick_zone_cutoff)
			input->OnAction(g_pGameActions->xi_rotateyaw, eAAM_Always, yaw);
		else
			input->OnAction(g_pGameActions->xi_rotateyaw, eAAM_Always, 0);
	}
	else
	{
		const int step = PollSnapTurn(yaw);
		if (step < 0)
			input->OnSnapTurnLeft();
		else if (step > 0)
			input->OnSnapTurnRight();
	}

	if (jumpCrouch < g_pGameCVars->vr_controller_stick_action_threshold)
	{
		if (m_wasJumpActive && !isZoomed)
			input->OnAction(g_pGameActions->jump, eAAM_OnRelease, 0);
		m_wasJumpActive = false;
	}
	else
	{
		if (!m_wasJumpActive)
			input->OnAction(isZoomed ? g_pGameActions->zoom_in : g_pGameActions->jump, eAAM_OnPress, 1);
		m_wasJumpActive = true;
	}
	if (jumpCrouch > -g_pGameCVars->vr_controller_stick_action_threshold)
	{
		if (pPlayer->InZeroG() && m_wasCrouchActive)
			input->OnAction(g_pGameActions->crouch, eAAM_OnRelease, 0);
		m_wasCrouchActive = false;
	}
	else
	{
		if (!m_wasCrouchActive)
		{
			if (isZoomed)
			{
				input->OnAction(g_pGameActions->zoom_out, eAAM_OnPress, 1);
			}
			else if (pPlayer->InZeroG())
			{
				input->OnAction(g_pGameActions->crouch, eAAM_OnPress, 1);
			}
			else if (pPlayer->GetStance() == STANCE_CROUCH)
			{
				input->OnAction(g_pGameActions->crouch, eAAM_OnRelease, 0);
				input->OnAction(g_pGameActions->prone, eAAM_OnPress, 1);
			}
			else
			{
				// as prone is a toggle, might need to deactivate it
				if (pPlayer->GetStance() == STANCE_PRONE)
					input->OnAction(g_pGameActions->prone, eAAM_OnPress, 1);
				input->OnAction(g_pGameActions->crouch, eAAM_OnPress, 1);
			}
		}
		m_wasCrouchActive = true;
	}
}

void OpenXRInput::UpdateGripAmount()
{
	XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
	getInfo.subactionPath = XR_NULL_PATH;

	for (int side = 0; side < 2; ++side)
	{
		XrActionStateFloat squeeze{ XR_TYPE_ACTION_STATE_FLOAT };
		getInfo.action = m_grip[side];
		xrGetActionStateFloat(m_session, &getInfo, &squeeze);
		m_gripAmount[side] = squeeze.isActive ? squeeze.currentState : 0.f;
		bool wasDown = m_gripDown[side];
		m_gripDown[side] = m_gripAmount[side] >= (wasDown ? 0.45f : 0.6f);
		m_gripPressed[side] = m_gripDown[side] && !wasDown;

		XrActionStateFloat trigger{ XR_TYPE_ACTION_STATE_FLOAT };
		getInfo.action = m_trigger[side];
		xrGetActionStateFloat(m_session, &getInfo, &trigger);
		m_triggerAmount[side] = trigger.isActive ? trigger.currentState : 0.f;
		m_triggerDown[side] = m_triggerAmount[side] >= (m_triggerDown[side] ? 0.45f : 0.6f);
	}
}

void OpenXRInput::PauseWeaponInput(bool keepMountedView)
{
	ReleasePrimaryFire();
	gVR->ResetMountedGun(keepMountedView);
	gVR->UpdateWeaponInertia(nullptr);
	gVR->ResetWeaponStabilization();
	gVR->ReleaseScopeDial();
	gVR->CancelManualReload();
	gVR->PauseGrenadeInput();
	m_meleeSwingSpent[0] = m_meleeSwingSpent[1] = false;
	m_weaponInputActive = false;
	m_reload.timePressed = -1;
	m_reload.longPressActive = false;
	for (int side = 0; side < 2; ++side)
	{
		ReleasePistolTrigger(side);
		// The pointing hand can relax and re-grip the hidden SOCOM before leaving.
		if (gVR->IsWeaponMenuActive() && gVR->GetWeaponMenuHand() == side && gVR->GetHeldPistol(side))
			m_gripReleasedWhilePaused[side] = !m_gripDown[side];
		else
			m_gripReleasedWhilePaused[side] |= !m_gripDown[side];
		m_grenadeTypePressedAt[side] = -1.f;
	}
}

void OpenXRInput::ResetWeaponInput()
{
	PauseWeaponInput();
	m_grenadeTypeButtonCaptured[0] = m_grenadeTypeButtonCaptured[1] = false;
	gVR->ResetWeaponGrip();
	gVR->ResetGrenadeGrip();
}

void OpenXRInput::ReleasePrimaryFire()
{
	m_primaryFireReady = false;
	if (m_primaryFireActive)
	{
		CPlayer* player = gVR->GetLocalPlayer();
		IPlayerInput* input = player ? player->GetPlayerInput() : nullptr;
		if (input)
			input->OnAction(g_pGameActions->attack1, eAAM_OnRelease, 0.f);
		m_primaryFireActive = false;
	}
}

void OpenXRInput::ReleasePistolTrigger(int side)
{
	m_pistolTriggerReady[side] = false;
	if (m_pistolFiring[side])
	{
		CWeapon* pistol = gVR->GetHeldPistol(side);
		if (pistol && pistol->GetEntityId() == m_pistolFiring[side]
			&& !gVR->IsWeaponHeldOnlyByOffHand(pistol->GetEntityId()))
			pistol->StopVRPistolFire();
		m_pistolFiring[side] = 0;
	}
}

void OpenXRInput::UpdatePistolInput(int side, CWeapon* pistol, BooleanAction& reload)
{
	if (!pistol || !HasControllerPose(side) || pistol->IsModifying()
		|| gVR->IsWeaponHeldOnlyByOffHand(pistol->GetEntityId()))
	{
		ReleasePistolTrigger(side);
		return;
	}

	// A/X belongs to the held item. A press begun before drawing cannot reload it.
	reload.timePressed = -1.f;
	reload.longPressActive = false;
	const XrActionStateBoolean reloadState = ReadBooleanAction(reload);
	if (!m_grenadeTypeButtonCaptured[side] && reloadState.isActive && reloadState.changedSinceLastSync && reloadState.currentState
		&& !pistol->IsBusy())
	{
		if (pistol->UsesVRManualReload())
			gVR->EjectPistolMagazine(*pistol);
		else if (pistol->CanReload())
		{
			if (pistol->IsWeaponRaised())
				pistol->RaiseWeapon(false);
			pistol->Reload();
		}
	}

	if (!m_triggerDown[side])
	{
		ReleasePistolTrigger(side);
		m_pistolTriggerReady[side] = true;
	}
	else if (m_pistolTriggerReady[side])
	{
		m_pistolTriggerReady[side] = false;
		// Releasing the slide consumes this press, even if the trigger stays down.
		if (pistol->UsesVRManualReload() && gVR->ReleasePistolSlide(*pistol))
			return;
		m_pistolFiring[side] = pistol->GetEntityId();
		pistol->StartVRPistolFire();
	}
}

void OpenXRInput::UpdatePrimaryFire(bool enabled)
{
	XrActionStateBoolean state = ReadBooleanAction(m_primaryFire);
	if (!enabled || !state.isActive || !state.currentState)
	{
		ReleasePrimaryFire();
		m_primaryFireReady = enabled && state.isActive && !state.currentState;
		return;
	}

	if (m_primaryFireReady && state.changedSinceLastSync)
	{
		CPlayer* player = gVR->GetLocalPlayer();
		IPlayerInput* input = player ? player->GetPlayerInput() : nullptr;
		if (input)
		{
			input->OnAction(g_pGameActions->attack1, eAAM_OnPress, 1.f);
			m_primaryFireActive = true;
		}
		m_primaryFireReady = false;
	}
}

void OpenXRInput::UpdateWeaponScopes()
{
	CPlayer* player = gVR->GetLocalPlayer();
	if (!player)
		return;
	IPlayerInput* input = player->GetPlayerInput();
	if (!input)
		return;

	CWeapon* weapon = player->GetWeapon(player->GetCurrentItemId());
	if (!weapon || !weapon->HasScope())
		return;

	// Physical optics never start the game's fullscreen zoom. An existing
	// zoom (e.g. after changing the setting) still needs its release action.
	if (!weapon->IsZoomed() && !weapon->IsZooming() && gVRRenderer->UsesScopeLens(*weapon))
		return;

	bool twoHanded = gVR->IsOffHandGrabbingWeapon() && gVR->IsMainHandGrippingWeapon();
	if (!weapon->IsZoomed() && !weapon->IsZooming())
	{
		// if scope is close to eyes, activate weapon zoom mode
		if (!player->IsSwimming() && !player->IsSprinting() && twoHanded && gVR->IsHandNearHead(WEAPON_HAND, 0.25f))
		{
			input->OnAction(g_pGameActions->xi_zoom, eAAM_OnPress, 1);
		}
	}
	else
	{
		if (!twoHanded || !gVR->IsHandNearHead(WEAPON_HAND, 0.35f))
		{
			// either moved away from eye or let go with off hand, so stop zooming
			input->OnAction(g_pGameActions->xi_zoom, eAAM_OnPress, 1);
		}
	}
}

XrActionStateBoolean OpenXRInput::ReadBooleanAction(const BooleanAction& action)
{
	XrActionStateBoolean state{ XR_TYPE_ACTION_STATE_BOOLEAN };
	XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
	getInfo.action = action.handle;
	XR_CheckResult(xrGetActionStateBoolean(m_session, &getInfo, &state), "getting boolean action state", m_instance);
	return state;
}

bool OpenXRInput::UpdateGrenadeTypeButton(BooleanAction& action, int side, bool occupied)
{
	if (!occupied && !m_grenadeTypeButtonCaptured[side])
		return false;

	action.timePressed = -1.f;
	action.longPressActive = false;
	const XrActionStateBoolean state = ReadBooleanAction(action);
	const bool canCycle = gVR->CanCycleGrenade(side);
	if (!canCycle)
		m_grenadeTypePressedAt[side] = -1.f;
	if (!state.isActive || !state.currentState)
	{
		const float pressed = m_grenadeTypePressedAt[side];
		if (state.isActive && state.changedSinceLastSync && pressed >= 0.f
			&& gEnv->pTimer->GetAsyncCurTime() - pressed < action.longPressActivationTime)
			gVR->CycleGrenade(side);
		m_grenadeTypePressedAt[side] = -1.f;
		m_grenadeTypeButtonCaptured[side] = false;
	}
	else
	{
		m_grenadeTypeButtonCaptured[side] = true;
		if (state.changedSinceLastSync && canCycle)
			m_grenadeTypePressedAt[side] = gEnv->pTimer->GetAsyncCurTime();
	}
	return true;
}

void OpenXRInput::UpdateBooleanAction(BooleanAction& action, bool cycleSlotOnShortPress)
{
	CPlayer *pPlayer = static_cast<CPlayer *>(gEnv->pGame->GetIGameFramework()->GetClientActor());
	if (!pPlayer)
		return;
	IPlayerInput* input = pPlayer->GetPlayerInput();
	if (!input)
		return;

	XrActionStateBoolean state = ReadBooleanAction(action);

	if (!state.isActive || !action.onPress)
		return;

	if (action.onLongPress == nullptr)
	{
		if (state.changedSinceLastSync)
		{
			if ((state.currentState && !action.pressOnRelease) || (!state.currentState && action.pressOnRelease))
				input->OnAction(*action.onPress, eAAM_OnPress, 1.f);
			else if (!state.currentState && action.sendRelease)
				input->OnAction(*action.onPress, eAAM_OnRelease, 0.f);
		}
		return;
	}

	if (state.changedSinceLastSync && state.currentState == XR_TRUE)
	{
		action.timePressed = gEnv->pTimer->GetAsyncCurTime();
		action.cycleSlotOnShortPress = cycleSlotOnShortPress;
	}
	else if (state.changedSinceLastSync && state.currentState == XR_FALSE)
	{
		if (action.timePressed >= 0 && action.cycleSlotOnShortPress)
		{
			if (cycleSlotOnShortPress && gEnv->pTimer->GetAsyncCurTime() - action.timePressed < action.longPressActivationTime)
			{
				ReleasePrimaryFire();
				gVR->CycleWeaponSlot();
			}
		}
		else if (action.longPressActive && action.onLongPress && action.sendLongRelease)
		{
			input->OnAction(*action.onLongPress, eAAM_OnRelease, 0);
		}
		else if (action.timePressed >= 0 && !action.longPressActive)
		{
			// we are only activating on release to distinguish from a long press
			input->OnAction(*action.onPress, eAAM_OnPress, 1);
			if (action.sendRelease)
			{
				input->OnAction(*action.onPress, eAAM_OnRelease, 0);
			}
		}
		action.timePressed = -1;
		action.longPressActive = false;
	}

	if (state.currentState == XR_TRUE && action.timePressed >= 0 && !action.longPressActive && !action.cycleSlotOnShortPress)
	{
		float curTime = gEnv->pTimer->GetAsyncCurTime();
		if (curTime - action.timePressed >= action.longPressActivationTime)
		{
			action.longPressActive = true;
			input->OnAction(*action.onLongPress, eAAM_OnPress, 1);
		}
	}
}

void OpenXRInput::UpdateBooleanActionForMenu(BooleanAction& action, EDeviceId device, EKeyId key)
{
	action.timePressed = -1;

	CFlashMenuObject* menu = g_pGame->GetMenu();
	if (!menu || !menu->IsMenuActive())
		return;

	XrActionStateBoolean state{ XR_TYPE_ACTION_STATE_BOOLEAN };
	XrActionStateGetInfo getInfo{ XR_TYPE_ACTION_STATE_GET_INFO };
	getInfo.subactionPath = XR_NULL_PATH;
	getInfo.action = action.handle;
	XR_CheckResult(xrGetActionStateBoolean(m_session, &getInfo, &state), "getting boolean action state", m_instance);

	if (!state.isActive || !state.changedSinceLastSync)
		return;

	if (key == eKI_XI_A)
	{
		// forward mouse clicks to ImGui
		ImGui::GetIO().AddMouseButtonEvent(0, state.currentState);
	}
	if (!ImGui::GetIO().WantCaptureMouse)
	{
		SInputEvent event;
		event.deviceId = device;
		event.keyId = key;
		event.state = state.currentState ? eIS_Pressed : eIS_Released;
		menu->OnInputEvent(event);
		gVRRenderer->GuiClickedUnfocussed();
	}
}

void OpenXRInput::UpdateControllerPoses()
{
	const XrSpaceLocationFlags validPoseFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
	const float smoothingStep = max(1.f, g_pGameCVars->vr_controller_smoothing_speed) * gEnv->pTimer->GetRealFrameTime();
	const float rotationBlend = 1.f - expf(-smoothingStep);

	for (int i = 0; i < 2; ++i)
	{
		XrSpaceLocation location{ XR_TYPE_SPACE_LOCATION };
		XrResult result = xrLocateSpace(m_gripSpace[i], m_trackingSpace, gXR->GetNextFrameDisplayTime(), &location);
		if (!XR_CheckResult(result, "locating grip space", m_instance) || (location.locationFlags & validPoseFlags) != validPoseFlags)
		{
			m_controllerPoseValid[i] = false;
			continue;
		}

		// the grip pose has a peculiar orientation that we need to fix
		Matrix33 correction = Matrix33::CreateRotationX(-gf_PI/2);
		Matrix34 controllerTransform = OpenXRToCrysis(location.pose.orientation, location.pose.position) * correction;

		Vec3 controllerPos = controllerTransform.GetTranslation();
		Quat controllerRot = Quat(controllerTransform);
		m_rawControllerPos[i] = controllerPos;

		if (!g_pGameCVars->vr_controller_smoothing || !m_controllerPoseValid[i])
		{
			m_controllerPos[i] = controllerPos;
			m_controllerRot[i] = controllerRot;
			m_controllerPoseValid[i] = true;
			continue;
		}

		// Catch up faster on large hand movements while smoothing small tracking changes.
		float positionSpeedScale = max(1.f, 100.f * controllerPos.GetDistance(m_controllerPos[i]));
		float positionBlend = 1.f - expf(-smoothingStep * positionSpeedScale);
		m_controllerPos[i] = Vec3::CreateLerp(m_controllerPos[i], controllerPos, positionBlend);
		m_controllerRot[i] = Quat::CreateSlerp(m_controllerRot[i], controllerRot, rotationBlend);
	}
}

bool OpenXRInput::CalcControllerHudIntersection(int hand, float& x, float& y)
{
	hand = clamp_tpl(hand, 0, 1);

	XrSpaceLocation location{ XR_TYPE_SPACE_LOCATION };
	XR_CheckResult(xrLocateSpace(m_gripSpace[hand], m_trackingSpace, gXR->GetNextFrameDisplayTime(), &location), "locating grip space", m_instance);
	// need to massage the pose orientation a little bit to work in our favour
	Matrix33 correction = Matrix33::CreateRotationXYZ(Ang3(-gf_PI/3, 0, 0));
	Matrix34 controllerTransform = OpenXRToCrysis(location.pose.orientation, location.pose.position) * correction;

	XrPosef hudPose = gXR->GetHudPose();
	Matrix34 hudTransform = OpenXRToCrysis(hudPose.orientation, hudPose.position);
	hudTransform.InvertFast();

	Matrix34 controllerInHudSpace = hudTransform * controllerTransform;

	Vec3 pos = controllerInHudSpace.GetTranslation();
	Vec3 dir = controllerInHudSpace.GetColumn1();

	if (dir.y <= 0.01)
		return false;

	float t = -pos.y / dir.y;
	if (t < 0)
		return false;

	Vec2 intersection(pos.x + t * dir.x, pos.z + t * dir.z);
	Vec2 hudSize(gXR->GetHudWidth(), gXR->GetHudHeight());
	Vec2 upperLeft = -.5f * hudSize;

	intersection -= upperLeft;
	intersection.x /= hudSize.x;
	intersection.y /= hudSize.y;
	x = intersection.x;
	y = 1 - intersection.y;
	return (x >= 0 && x <= 1 && y >= 0 && y <= 1);
}

void OpenXRInput::DestroyAction(XrAction& action)
{
	xrDestroyAction(action);
	action = XR_NULL_HANDLE;
}
