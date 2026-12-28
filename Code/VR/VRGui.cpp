#include "StdAfx.h"
#include "VRGui.h"

#include "GameCVars.h"
#include "imgui.h"
#include "imgui_markdown.h"
#include "OpenXRRuntime.h"
#include "VRManager.h"
#include "VRRenderer.h"
#include "backends/imgui_impl_dx10.h"
#include "Menus/OptionsManager.h"

static void OpenLinkInBrowser(const std::string& url)
{
	ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNOACTIVATE);
	Sleep(5000);
	SwitchToThisWindow((HWND)gEnv->pRenderer->GetHWND(), TRUE);
}

static void MarkdownLinkCallback(ImGui::MarkdownLinkCallbackData data)
{
	std::string url(data.link, data.linkLength);
	if (!data.isImage)
	{
		OpenLinkInBrowser(url);
	}
}

void VRGui::Init(ID3D10Device* device)
{
	LoadManualSections();
	ImGui::CreateContext();
	ImGui_ImplDX10_Init(device);
	ImGui::StyleColorsDark();
	SetScale(1.0f);
}

void VRGui::Shutdown()
{
	ImGui_ImplDX10_Shutdown();
	ImGui::DestroyContext();
}

void VRGui::SetScale(float scale)
{
	if (scale != m_currentScale)
	{
		m_currentScale = scale;
		ReloadFonts(scale);
		SetupStyle(scale);
	}
}

void VRGui::ClickedNoFocus()
{
	CloseSettingsMenu();
	m_manualWindowOpen = false;
}

void VRGui::Render(bool binocularDot)
{
	if (!gVR->IsInitialized())
		return;

	Vec2i windowSize = gVRRenderer->GetWindowSize();
	Vec2i renderSize = gVR->GetRenderSize();
	if (!binocularDot)
		SetScale(g_pGameCVars->vr_gui_scale * windowSize.y / 1080.f * max(renderSize.y / windowSize.y, renderSize.x / windowSize.x));
	ImGui::GetIO().DisplaySize = ImVec2((float)renderSize.x, (float)renderSize.y);
	ImGui_ImplDX10_NewFrame();
	ImGui::NewFrame();

	ImGui::GetIO().MouseDrawCursor = !binocularDot && ImGui::GetIO().WantCaptureMouse;
	if (binocularDot)
	{
		const ImVec2 center(renderSize.x * 0.5f, renderSize.y * 0.5f);
		const float radius = max(1.f, renderSize.x * 0.0017f * min(3.f, g_pGameCVars->vr_binocular_dot_size));
		ImDrawList* draw = ImGui::GetForegroundDrawList();
		draw->AddCircleFilled(center, radius + max(1.f, radius * 0.55f), IM_COL32(0, 8, 12, 245));
		draw->AddCircleFilled(center, radius, IM_COL32(210, 255, 255, 255));
	}
	else
		Draw();

	ImGui::Render();
	ImGui_ImplDX10_RenderDrawData(ImGui::GetDrawData());
}

void VRGui::SetupStyle(float scale)
{
	ImGuiStyle& style = ImGui::GetStyle();
	style = ImGuiStyle();
	ImGui::StyleColorsDark();
	style.ItemSpacing = ImVec2(16, 16);
	style.ScaleAllSizes(scale);
}

void VRGui::ReloadFonts(float scale)
{
	ImFontAtlas* fonts = ImGui::GetIO().Fonts;
	fonts->Clear();

	LoadFont("fonts/DroidSans.ttf", 20 * scale);
	m_fontText = LoadFont("fonts/Karla-Regular.ttf", 16 * scale);
	// Weapon controls share this font and use the active game's localized labels.
	static const ImWchar weaponRanges[] = { 0x20, 0x024f, 0x0400, 0x052f, 0x2000, 0x206f, 0 };
	m_fontH1 = LoadFont("fonts/Roboto-Medium.ttf", 32 * scale, weaponRanges);
	m_fontH2 = LoadFont("fonts/Roboto-Medium.ttf", 26 * scale);
	m_fontH3 = LoadFont("fonts/Roboto-Medium.ttf", 20 * scale);

	ImGui_ImplDX10_InvalidateDeviceObjects();
	fonts->Build();
}

void VRGui::Draw()
{
	ImVec2 windowSize = ImGui::GetIO().DisplaySize;
	ImGui::Begin("VR", 0, ImGuiWindowFlags_NoBackground|ImGuiWindowFlags_NoDecoration|ImGuiWindowFlags_NoTitleBar);
	ImGui::SetWindowPos(ImVec2(0.02f * windowSize.x, 0.85f * windowSize.y));
	ImGui::SetWindowSize(ImVec2(0.96f * windowSize.x, 0.2f * windowSize.y));
	m_settingsMenuOpen = ImGui::Button("VR Settings") || m_settingsMenuOpen;

	m_manualWindowOpen = ImGui::Button("VR Manual") || m_manualWindowOpen;
	ImGui::SameLine();

	if (ImGui::Button("Donate"))
	{
		OpenLinkInBrowser("https://ko-fi.com/fholger");
	}

	if (SAFE_MENU_FUNC_RET(IsIngameMenuActive()))
	{
		ImGui::SameLine(0.85f * windowSize.x);
		if (ImGui::Button("Quick Save"))
		{
			SAFE_MENU_FUNC(ShowInGameMenu(false));
			gEnv->pConsole->ExecuteString("save");
		}
	}

	ImGui::End();

	if (m_settingsMenuOpen)
	{
		DrawSettingsMenu();
	}

	if (m_manualWindowOpen)
	{
		DrawManualWindow();
	}

	bool welcomeMessageOpen = g_pGameCVars->vr_welcome_message;
	if (welcomeMessageOpen)
	{
		ImGui::Begin("Welcome to Crysis VR", &welcomeMessageOpen);
		ImGui::SetWindowPos(ImVec2(0.25f * windowSize.x, 0.3f * windowSize.y));
		ImGui::SetWindowSize(ImVec2(0.5f * windowSize.x, 0.4f * windowSize.y));
		ImGui::TextWrapped("Please take a moment to look through the VR Settings menu to adjust the experience to your liking. Also have a look at the VR Manual which should answer any question you have about how the game is controlled in VR with motion controllers.");
		ImGui::TextWrapped("IMPORTANT: TURN OFF ANTI-ALIASING in the game's system settings graphics menu! It causes instabilities and crashes in VR.");
		ImGui::TextWrapped("Save before and restart the game after changing any graphical ingame settings. Crashes may occur.");
		if (ImGui::Button("Got it"))
			welcomeMessageOpen = false;
		ImGui::End();
	}
	if (!welcomeMessageOpen && g_pGameCVars->vr_welcome_message)
	{
		g_pGameCVars->vr_welcome_message = 0;
		g_pGame->GetOptions()->WriteGameCfg();
	}
}

void VRGui::DrawSettingsMenu()
{
	ImVec2 windowSize = ImGui::GetIO().DisplaySize;
	int origWeaponHand = g_pGameCVars->vr_weapon_hand;
	int origMovementHand = g_pGameCVars->vr_movement_hand;
	if (m_vrResolutionScale == 0)
		m_vrResolutionScale = g_pGameCVars->vr_resolution_scale;

	bool settingsMenuOpen = m_settingsMenuOpen;
	ImGui::Begin("VR Settings", &settingsMenuOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
	ImGui::SetWindowPos(ImVec2(0.25f * windowSize.x, 0.25f * windowSize.y));
	ImGui::SetWindowSize(ImVec2(0.7f * windowSize.x, 0.7f * windowSize.y));
	ImGui::Text("Configure your VR experience here");

	if (ImGui::CollapsingHeader("Controls"))
	{
		ImGui::Text("Weapon hand");
		ImGui::SetItemTooltip("Choose which hand will hold and fire weapons");
		ImGui::SameLine(0.2f * windowSize.x);
		ImGui::RadioButton("Left##weapon", &g_pGameCVars->vr_weapon_hand, 0);
		ImGui::SameLine();
		ImGui::RadioButton("Right##weapon", &g_pGameCVars->vr_weapon_hand, 1);

		ImGui::Text("Movement hand");
		ImGui::SetItemTooltip("This hand's thumbstick is used for moving, other hand for turning");
		ImGui::SameLine(0.2f * windowSize.x);
		ImGui::RadioButton("Left##movement", &g_pGameCVars->vr_movement_hand, 0);
		ImGui::SameLine();
		ImGui::RadioButton("Right##movement", &g_pGameCVars->vr_movement_hand, 1);

		ImGui::Text("Suit menu hand");
		ImGui::SetItemTooltip("Choose which hand will control the suit menu selection");
		ImGui::SameLine(0.2f * windowSize.x);
		ImGui::RadioButton("Left##suit", &g_pGameCVars->vr_suit_hand, 0);
		ImGui::SameLine();
		ImGui::RadioButton("Right##suit", &g_pGameCVars->vr_suit_hand, 1);

		const char* turnOptions[] = { "Smooth turn", "Snap Turn 15", "Snap Turn 30", "Snap Turn 45", "Snap Turn 60", "Snap Turn 75", "Snap Turn 90" };
		ImGui::Combo("Turn mode", &g_pGameCVars->vr_turn_mode, turnOptions, IM_ARRAYSIZE(turnOptions));

		ImGui::SliderFloat("Smooth turn speed", &g_pGameCVars->vr_controller_yaw_speed, 15, 180, "%.1f");

		bool invertVehicleY = g_pGameCVars->vr_vehicle_invert_y;
		ImGui::Checkbox("Invert look Y-axis for vehicles and mounted guns", &invertVehicleY);
		g_pGameCVars->vr_vehicle_invert_y = invertVehicleY;
		ImGui::SliderFloat("Vehicle aim speed", &g_pGameCVars->vr_controller_vehicle_speed, 0.1f, 2.0f, "%.2f");

		ImGui::Text("Movement relative to");
		ImGui::SetItemTooltip("Choose if movement direction is relative to head or controller");
		ImGui::SameLine(0.2f * windowSize.x);
		ImGui::RadioButton("Head", &g_pGameCVars->vr_movement_mode, 0);
		ImGui::SameLine();
		ImGui::RadioButton("Controller", &g_pGameCVars->vr_movement_mode, 1);

		bool controllerSmoothing = g_pGameCVars->vr_controller_smoothing;
		if (ImGui::Checkbox("Enable hand smoothing", &controllerSmoothing))
			g_pGameCVars->vr_controller_smoothing = controllerSmoothing;

		float handSmoothingMs = 1000.f / max(1.f, g_pGameCVars->vr_controller_smoothing_speed);
		ImGui::BeginDisabled(!controllerSmoothing);
		if (ImGui::SliderFloat("Hand smoothing strength", &handSmoothingMs, 5.f, 200.f, "%.0f ms", ImGuiSliderFlags_AlwaysClamp))
			g_pGameCVars->vr_controller_smoothing_speed = 1000.f / handSmoothingMs;
		ImGui::SetItemTooltip("Higher values steady both hands more and add more delay to hand rotation.");
		ImGui::EndDisabled();
	}

	if (ImGui::CollapsingHeader("Weapons"))
	{
		ImGui::SliderFloat("Inventory distance", &g_pGameCVars->vr_inventory_distance, 0.05f, 0.50f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Adjust the distance of the grenade pickup point in front of your body.");
		bool weaponCrosshair = g_pGameCVars->vr_weapon_crosshair;
		ImGui::Checkbox("Crosshair helper for player weapons", &weaponCrosshair);
		ImGui::SetItemTooltip("Draws a small sphere to help you aim");
		g_pGameCVars->vr_weapon_crosshair = weaponCrosshair;

		ImGui::SliderFloat("Support trigger smoothing", &g_pGameCVars->vr_weapon_stabilization_ms, 0.f, 400.f, "%.0f ms", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Hold the trigger on your support hand to steady your aim. Higher values smooth more. Set to 0 to disable.");
		ImGui::BeginDisabled(g_pGameCVars->vr_weapon_stabilization_ms <= 0.f);
		float sensitivity = 100.f * g_pGameCVars->vr_weapon_aim_sensitivity;
		if (ImGui::SliderFloat("Support trigger sensitivity", &sensitivity, 5.f, 100.f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
			g_pGameCVars->vr_weapon_aim_sensitivity = 0.01f * sensitivity;
		ImGui::SetItemTooltip("At 25%, turning your hands by 12 degrees moves your aim by 3 degrees. Release the trigger to return smoothly to normal aim.");
		ImGui::SliderFloat("Weapon aim hold", &g_pGameCVars->vr_weapon_hold_deg, 0.f, 0.25f, "%.2f deg", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Ignore tiny movements while steadying your aim. Lower this for finer corrections. Set to 0 for constant smoothing.");
		ImGui::EndDisabled();

		bool acog = g_pGameCVars->vr_acog_pip != 0;
		ImGui::Checkbox("ACOG 4x VR lens (experimental)", &acog);
		ImGui::SetItemTooltip("Look down the scope with either eye. Disable to use the original 2D zoom.");
		g_pGameCVars->vr_acog_pip = acog;
		if (acog)
		{
			bool adaptive = g_pGameCVars->vr_acog_adaptive != 0;
			ImGui::Checkbox("Adaptive ACOG resolution", &adaptive);
			ImGui::SetItemTooltip("Disable if the scope image is cropped or black on your system.");
			g_pGameCVars->vr_acog_adaptive = adaptive;
			bool stableShadows = g_pGameCVars->vr_acog_stable_shadows != 0;
			ImGui::Checkbox("Stabilize ACOG shadows", &stableShadows);
			ImGui::SetItemTooltip("Refresh sun shadows each frame while aiming. May cost GPU time.");
			g_pGameCVars->vr_acog_stable_shadows = stableShadows;
		}
		if (acog && ImGui::TreeNode("ACOG lens alignment"))
		{
			g_pGameCVars->vr_acog_radius_mm = min(g_pGameCVars->vr_acog_radius_mm, 12.f);
			ImGui::SliderFloat("Lens radius", &g_pGameCVars->vr_acog_radius_mm, 5.f, 12.f, "%.1f mm", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SliderFloat("Right", &g_pGameCVars->vr_acog_right_mm, -40.f, 40.f, "%.1f mm", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SliderFloat("Up", &g_pGameCVars->vr_acog_up_mm, -50.f, 50.f, "%.1f mm", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SliderFloat("Forward", &g_pGameCVars->vr_acog_forward_mm, -100.f, 100.f, "%.1f mm", ImGuiSliderFlags_AlwaysClamp);
			ImGui::TreePop();
		}

		ImGui::SliderFloat("Vert. weapon angle offset", &g_pGameCVars->vr_weapon_pitch_offset, -45.f, 45.f);
		ImGui::SetItemTooltip("Change the gun pitch relative to your controller");
		ImGui::SliderFloat("Horz. weapon angle offset", &g_pGameCVars->vr_weapon_yaw_offset, -45.f, 45.f);
		ImGui::SetItemTooltip("Change the gun yaw relative to your controller");

		ImGui::SliderFloat("Melee trigger velocity", &g_pGameCVars->vr_melee_trigger_velocity, 0.1f, 5.f);
		ImGui::SetItemTooltip("Adjust this if you find triggering melee attacks too easy or too hard");
	}

	if (ImGui::CollapsingHeader("Haptics"))
	{
		bool hapticsEnabled = g_pGameCVars->vr_haptics_enabled;
		ImGui::Checkbox("Enable controller haptics", &hapticsEnabled);
		g_pGameCVars->vr_haptics_enabled = hapticsEnabled;
		ImGui::SliderFloat("Haptics strength", &g_pGameCVars->vr_haptics_strength, 0.f, 2.f);

		ImGui::SliderFloat("bHaptics vest strength", &g_pGameCVars->vr_bhaptics_strength, 0.f, 2.f);
	}

	if (ImGui::CollapsingHeader("Comfort"))
	{
		ImGui::SliderFloat("Binocular horizon at 8x", &g_pGameCVars->vr_binocular_horizon, 24.f, 80.f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Base horizon distance. Increase to move the scene farther away. Zoom reduction adjusts the horizon automatically.");
		float depth = 100.f * g_pGameCVars->vr_binocular_depth;
		if (ImGui::SliderFloat("Binocular stereo depth", &depth, 0.f, 100.f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
			g_pGameCVars->vr_binocular_depth = depth * 0.01f;
		ImGui::SetItemTooltip("Base stereo depth before zoom reduction. At 0% both eyes share one image.");
		bool reduceStereo = g_pGameCVars->vr_binocular_zoom_reduction != 0;
		ImGui::Checkbox("Reduce stereo at high zoom", &reduceStereo);
		g_pGameCVars->vr_binocular_zoom_reduction = reduceStereo;
		ImGui::SetItemTooltip("Gradually halves stereo depth at 8x while keeping targets around 64 m at the same apparent depth.");
		bool hideOverlay = g_pGameCVars->vr_binocular_hide_overlay != 0;
		ImGui::Checkbox("Hide binocular overlay", &hideOverlay);
		g_pGameCVars->vr_binocular_hide_overlay = hideOverlay;
		ImGui::SetItemTooltip("Hide the HUD, rangefinder and dot in the binocular view to check the scene on its own.");
		ImGui::SliderFloat("Binocular minimum distance", &g_pGameCVars->vr_binocular_distance, 1.f, 20.f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Increase this limit if nearby targets feel too close.");
		ImGui::SliderFloat("Binocular dot size", &g_pGameCVars->vr_binocular_dot_size, 0.f, 3.f, "%.1fx", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Set to 0 to show only the original reticle.");
		ImGui::SliderFloat("Binocular view smoothing", &g_pGameCVars->vr_binocular_smoothing_ms, 0.f, 200.f, "%.0f ms", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Base smoothing time for slow movements, multiplied by magnification. Zero disables smoothing and aim hold.");
		ImGui::BeginDisabled(g_pGameCVars->vr_binocular_smoothing_ms <= 0.f);
		ImGui::SliderFloat("Binocular aim hold at 8x", &g_pGameCVars->vr_binocular_hold_deg, 0.f, 0.25f, "%.2f deg", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("Holds the view during tiny head movements and follows larger turns quickly. Set to 0 for constant smoothing.");
		ImGui::EndDisabled();
		bool seatedMode = g_pGameCVars->vr_seated_mode;
		ImGui::Checkbox("Seated Mode", &seatedMode);
		g_pGameCVars->vr_seated_mode = seatedMode;

		const char* CutsceneOptions[] = {"VR", "2D Cinema", "3D Cinema"};
		int cutsceneMode = g_pGameCVars->vr_cutscenes_2d ? (g_pGameCVars->vr_cinema_3d ? 2 : 1) : 0;
		ImGui::Combo("Cutscene mode", &cutsceneMode, CutsceneOptions, IM_ARRAYSIZE(CutsceneOptions));
		g_pGameCVars->vr_cutscenes_2d = cutsceneMode > 0;
		g_pGameCVars->vr_cinema_3d = cutsceneMode == 2;

		bool vehicle2D = g_pGameCVars->vr_vehicle_2d;
		ImGui::Checkbox("Switch to 2D mode when driving vehicles", &vehicle2D);
		g_pGameCVars->vr_vehicle_2d = vehicle2D;

		bool disableScreenShake = g_pGameCVars->vr_disable_camerashakes;
		ImGui::Checkbox("Disable screen shakes", &disableScreenShake);
		g_pGameCVars->vr_disable_camerashakes = disableScreenShake;
	}

	if (ImGui::CollapsingHeader("Miscellaneous"))
	{
		ImGui::Text("Mirrored eye");
		ImGui::SetItemTooltip("Choose which eye will be shown in the game's desktop window");
		ImGui::SameLine(0.2f * windowSize.x);
		ImGui::RadioButton("Left##eye", &g_pGameCVars->vr_mirror_eye, 0);
		ImGui::SameLine();
		ImGui::RadioButton("Right##eye", &g_pGameCVars->vr_mirror_eye, 1);

		bool hideHud = g_pGameCVars->vr_hide_hud;
		ImGui::Checkbox("Hide ingame HUD", &hideHud);
		g_pGameCVars->vr_hide_hud = hideHud;

		if (!m_viewDistancePercent)
			m_viewDistancePercent = clamp_tpl(g_pGameCVars->vr_view_distance_percent, 100, 200);
		ImGui::SliderInt("View distance", &m_viewDistancePercent, 100, 200, "%d%%", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("100%% compensates for headset FOV at your current object quality. Higher values reduce pop-in at a performance cost. Applies when you close VR Settings.");

		bool frustumTweaks = g_pGameCVars->vr_enable_frustum_tweaks;
		ImGui::Checkbox("Optimized frustum culling", &frustumTweaks);
		ImGui::SetItemTooltip("Avoids drawing objects not visible in the HMD.\nYou may want to disable this if you intend to record the game window");
		g_pGameCVars->vr_enable_frustum_tweaks = frustumTweaks;

		ImGui::SliderFloat("Render resolution scale", &m_vrResolutionScale, 0.5f, 2.f);
	}

	if (ImGui::Button("Close") || !settingsMenuOpen)
	{
		CloseSettingsMenu();
	}

	ImGui::End();

	if (origWeaponHand != g_pGameCVars->vr_weapon_hand || origMovementHand != g_pGameCVars->vr_movement_hand)
	{
		// we need to update controller bindings based on the chosen hand settings
		gVR->ReinitializeXR();
	}
}

void VRGui::DrawManualWindow()
{
	ImVec2 windowSize = ImGui::GetIO().DisplaySize;

	ImGui::Begin("VR Manual", &m_manualWindowOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
	ImGui::Spacing();
	ImGui::SetWindowPos(ImVec2(0.1f * windowSize.x, 0.1f * windowSize.y));
	ImGui::SetWindowSize(ImVec2(0.8f * windowSize.x, 0.8f * windowSize.y));

	ImGui::BeginGroup();
	for (int i = 0; i < m_manualSections.size(); i++)
	{
		if (ImGui::Selectable(m_manualSections[i].name.c_str(), m_currentManualSection == i, 0, ImVec2(.15f * windowSize.x, 0)))
			m_currentManualSection = i;
	}
	ImGui::EndGroup();
	ImGui::SameLine();

	ImGui::MarkdownConfig config;
	config.headingFormats[0] = { m_fontH1, true };
	config.headingFormats[1] = { m_fontH2, true };
	config.headingFormats[2] = { m_fontH3, false };
	config.linkCallback = &MarkdownLinkCallback;
	ImGui::BeginChild("manual_text");
	ImGui::PushFont(m_fontText);
	if (m_currentManualSection >= 0 && m_currentManualSection < m_manualSections.size())
	{
		const ManualSection& section = m_manualSections[m_currentManualSection];
		ImGui::Markdown(section.content.data(), section.content.size(), config);
	}
	ImGui::PopFont();
	ImGui::EndChild();

	ImGui::End();
}

void VRGui::LoadManualSections()
{
	_finddata_t fd;
	intptr_t handle = gEnv->pCryPak->FindFirst("Manual/*.md", &fd, ICryPak::FLAGS_ONLY_MOD_DIRS);
	if (handle >= 0)
	{
		do
		{
			CryLogAlways("Found manual file: %s", fd.name);
			ManualSection section;
			section.filename = fd.name;
			section.name = section.filename.substr(3, section.filename.length() - 6).replace('_', ' ');

			CryStringLocal filepath = "Manual/" + section.filename;
			CCryFile file(filepath.c_str(), "r");
			size_t fileSize = file.GetLength();

			section.content.resize(fileSize);
			file.ReadRaw(section.content.data(), fileSize);

			m_manualSections.emplace_back(section);
		}
		while (gEnv->pCryPak->FindNext(handle, &fd) >= 0);
		gEnv->pCryPak->FindClose(handle);
	}
}

void VRGui::CloseSettingsMenu()
{
	if (m_settingsMenuOpen)
	{
		// make sure any changes we made get saved to the game.cfg file
		if (m_vrResolutionScale != 0.f)
			g_pGameCVars->vr_resolution_scale = m_vrResolutionScale;
		if (m_viewDistancePercent)
		{
			g_pGameCVars->vr_view_distance_percent = m_viewDistancePercent;
			m_viewDistancePercent = 0;
		}
		g_pGame->GetOptions()->WriteGameCfg();
		m_settingsMenuOpen = false;
	}
}

ImFont* VRGui::LoadFont(const char* filename, float fontSize, const unsigned short* ranges)
{
	CCryFile file;
	if (!file.Open(filename, "rb"))
	{
		CryLogAlways("ERROR: Failed to open font file %s", filename);
		return nullptr;
	}

	size_t dataSize = file.GetLength();
	void* data = IM_ALLOC(dataSize);
	file.ReadRaw(data, dataSize);

	return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data, dataSize, fontSize, nullptr, ranges);
}
