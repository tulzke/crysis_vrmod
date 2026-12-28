#include "StdAfx.h"
#include "VRManager.h"

#include "Game.h"
#include "GameCVars.h"
#include "HandPoses.h"
#include "ICryPak.h"
#include "OpenXRRuntime.h"
#include "Player.h"
#include "VRRenderer.h"
#include "VRRenderUtils.h"
#include "Weapon.h"
#include <imgui.h>
#include <backends/imgui_impl_dx10.h>

namespace
{
	// Metres in a plane facing the headset. Row zero is the cycle button.
	constexpr float halfWidth = 0.058f;
	constexpr float halfHeight = 0.017f;
	constexpr float rowPitch = 0.039f;
	constexpr float touchDepth = 0.035f;

	float RowDirection(const string& slot)
	{
		// Rifles and SOCOM use different helpers for their light/laser combo.
		const bool down = slot == "magazine" || slot == "shell_grenade" || slot == "attachment_side"
			|| slot == "attachment_bottom" || slot == "attachment_bottom_02" || slot == "attachment_bottom_LAM";
		return down ? -1.f : 1.f;
	}

	Vec3 ControlOffset(const CHUD::SWeaponAccessorySlot& slot, int hand)
	{
		const string& name = slot.name;
		if (name == "attachment_top")
			return Vec3(0, 0, 0.085f);
		if (name == "magazine" || name == "attachment_bottom" || name == "shell_grenade")
			return Vec3(0, 0, -0.07f);
		for (const auto& option : slot.options)
			if (option.id == "Silencer" || option.id == "SOCOMSilencer")
				return Vec3(0, 0.045f, 0.035f);
		return Vec3(hand ? 0.075f : -0.075f, 0, 0);
	}

	// A gap can retain an open list but never activate one of its rows.
	int TouchRow(float x, float y, float z, int last)
	{
		const int row = std::min(last, std::max(0, (int)floorf(y / rowPitch + 0.5f)));
		const float dy = fabsf(y - row * rowPitch);
		if (fabsf(x) <= halfWidth && dy <= halfHeight && fabsf(z) <= touchDepth)
			return row;
		const float margin = 0.012f;
		if (last && fabsf(x) <= halfWidth + margin && dy <= halfHeight + margin && fabsf(z) <= touchDepth + margin)
			return -1;
		return -2;
	}

	int SelectedOption(int row, int current, int count)
	{
		return row ? row - 1 : (current + 1) % count;
	}

	// VRMod ships an English game_text_messages.xml with edited tutorials. Read
	// the original vocabulary without replacing any entries in the global HUD.
	// Some item IDs differ in case from the label (LAMRifleFlashLight).
	using LabelTable = std::map<string, string, stl::less_stricmp<string>>;

	bool ReadGameMessages(const char* language, std::vector<char>& xml)
	{
		// Use the already mounted language pack. A second OpenArchive on an
		// active pack can fail. The loose English VR tutorial file is not in a pak.
		const char* messages = "Languages/game_text_messages.xml";
		const unsigned flags = ICryPak::FLAGS_IGNORE_MOD_DIRS | ICryPak::FLAGS_COPY_DEST_ALWAYS;
		char path[ICryPak::g_nMaxPath];
		CCryFile mounted;
		if (gEnv->pCryPak->AdjustFileName(messages, path, flags)
			&& mounted.Open(path, "rb", ICryPak::FOPEN_HINT_QUIET) && mounted.IsInPak())
		{
			const size_t size = mounted.GetLength();
			if (size && size < xml.max_size())
			{
				xml.resize(size + 1);
				if (mounted.ReadRaw(xml.data(), size) == size)
				{
					CryLogAlways("[VR accessories] reading labels from %s", mounted.GetPakPath());
					return true;
				}
			}
		}

		// Fall back to the original archive if the mod still shadows the path.
		string filename;
		filename.Format("Localized/%s.pak", language);
		if (!gEnv->pCryPak->AdjustFileName(filename.c_str(), path, flags))
			return false;
		_smart_ptr<ICryArchive> archive = gEnv->pCryPak->OpenArchive(path,
			ICryArchive::FLAGS_READ_ONLY | ICryArchive::FLAGS_RELATIVE_PATHS_ONLY | ICryArchive::FLAGS_IGNORE_MODS);
		if (!archive)
			return false;
		auto file = archive->FindFile(messages);
		if (!file)
			file = archive->FindFile("languages\\game_text_messages.xml");
		if (!file)
			return false;
		xml.assign(size_t(archive->GetFileSize(file)) + 1, 0);
		return archive->ReadFile(file, xml.data()) == 0;
	}

	void LoadGameLabels(const char* language, LabelTable& labels)
	{
		std::vector<char> xml;
		if (!ReadGameMessages(language, xml))
		{
			CryLogAlways("[VR accessories] failed to read game_text_messages.xml from %s.pak", language);
			return;
		}
		const bool bom = xml.size() >= 4 && memcmp(xml.data(), "\xef\xbb\xbf", 3) == 0;
		XmlNodeRef book = gEnv->pSystem->LoadXmlFromString(xml.data() + (bom ? 3 : 0));
		XmlNodeRef sheet = book ? book->findChild("Worksheet") : XmlNodeRef();
		XmlNodeRef table = sheet ? sheet->findChild("Table") : XmlNodeRef();
		if (!table)
		{
			CryLogAlways("[VR accessories] no Worksheet/Table in %s game_text_messages.xml", language);
			return;
		}
		for (int i = 0; i < table->getChildCount(); ++i)
		{
			XmlNodeRef row = table->getChild(i);
			if (!row->isTag("Row"))
				continue;
			// SpreadsheetML omits empty cells. Column B holds the label key,
			// S holds the translation (D is the original English).
			const char* key = nullptr;
			int column = 0;
			for (int j = 0; j < row->getChildCount(); ++j)
			{
				XmlNodeRef cell = row->getChild(j);
				if (!cell->isTag("Cell"))
					continue;
				++column;
				if (cell->haveAttr("ss:Index"))
					cell->getAttr("ss:Index", column);
				else if (cell->haveAttr("Index"))
					cell->getAttr("Index", column);
				if (column != 2 && column != 19)
					continue;
				XmlNodeRef data = cell->findChild("Data");
				if (!data || !*data->getContent())
					continue;
				if (column == 2)
					key = data->getContent();
				else if (key)
					labels[key] = data->getContent();
			}
		}
	}

	string AccessoryLabel(const CHUD::SWeaponAccessorySlot::Option& option)
	{
		static string cachedLanguage;
		static LabelTable labels;
		const char* language = gEnv->pSystem->GetLocalizationManager()->GetLanguage();
		if (language && cachedLanguage != language)
		{
			cachedLanguage = language;
			labels.clear();
			if (stricmp(language, "English") != 0)
			{
				LoadGameLabels(language, labels);
				CryLogAlways("[VR accessories] %s: %u translated labels from the game", language, (unsigned)labels.size());
			}
		}
		const char* key = option.label.c_str();
		const auto found = labels.find(*key == '@' ? key + 1 : key);
		if (found != labels.end())
			return found->second;

		const wchar_t* text = g_pGame->GetHUD()->LocalizeWithParams(option.label.c_str(), false);
		const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
		if (bytes <= 1)
			return option.id;
		std::vector<char> utf8(bytes);
		WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8.data(), bytes, nullptr, nullptr);
		return utf8.data();
	}
}

bool VRManager::BeginWeaponAccessories(CWeapon& weapon, const std::vector<CHUD::SWeaponAccessorySlot>& slots)
{
	CPlayer* player = GetLocalPlayer();
	if (!player || !IsInitialized() || !gVRRenderer->ShouldRenderVR() || weapon.IsMounted())
		return false;

	CWeapon* model = &weapon;
	int hand = GetHandSide(WEAPON_HAND);
	if (UsesIndependentPistolGrip(weapon))
	{
		model = GetHeldPistol(hand);
		if (!model)
		{
			hand = 1 - hand;
			model = GetHeldPistol(hand);
		}
		if (!model)
			return false;
	}
	else if (weapon.IsDualWieldMaster())
		hand = 1;
	if (IsWeaponHeldOnlyByOffHand(model->GetEntityId()))
		hand = 1 - hand;

	if (!model->GetEntity()->GetCharacter(CItem::eIGS_FirstPerson) || IsHoldingGrenade(1 - hand))
		return false;

	if (!IsWeaponHeldOnlyByOffHand(model->GetEntityId()))
		DetachOffHandFromWeapon();
	CancelManualReload();

	auto& menu = m_weaponMenu;
	menu = WeaponMenu{};
	menu.weapon = weapon.GetEntityId();
	menu.model = model->GetEntityId();
	menu.pointer = 1 - hand;
	if (weapon.IsDualWieldMaster())
		menu.hidden = menu.model == menu.weapon ? weapon.GetDualWieldSlaveId() : menu.weapon;
	for (const auto& slot : slots)
	{
		AccessoryControl control;
		control.name = slot.name;
		control.bone = slot.bone;
		control.rowDirection = RowDirection(slot.name);
		control.offset = ControlOffset(slot, menu.pointer);
		for (const auto& option : slot.options)
			control.options.push_back({option.id, AccessoryLabel(option)});
		menu.controls.push_back(std::move(control));
	}
	if (menu.hidden)
		if (CWeapon* hidden = player->GetWeapon(menu.hidden))
			hidden->OnVREquipmentChanged();
	return true;
}

void VRManager::EndWeaponAccessories()
{
	const EntityId hidden = m_weaponMenu.hidden;
	m_weaponMenu = WeaponMenu{};
	CPlayer* player = GetLocalPlayer();
	if (hidden && player)
		if (CWeapon* pistol = player->GetWeapon(hidden))
			pistol->OnVREquipmentChanged();
}

void VRManager::UpdateWeaponAccessories(bool valid, bool triggerDown)
{
	auto& menu = m_weaponMenu;
	menu.visible = false;
	CHUD* hud = g_pGame->GetHUD();
	if (!valid || !gXR->ArePosesValid() || !hud || hud->GetModalHUD() != hud->GetWeaponMenu())
	{
		menu.expanded = menu.hovered = -1;
		menu.triggerReady = false;
		return;
	}

	CPlayer* player = GetLocalPlayer();
	CWeapon* weapon = hud->GetCurrentWeapon();
	CWeapon* model = player ? player->GetWeapon(menu.model) : nullptr;
	if (!model || !weapon || !IsWeaponMenuOwner(weapon->GetEntityId()) || !weapon->IsModifying())
	{
		hud->WeaponAccessoriesInterface(false, true);
		return;
	}
	if (!model->GetEntity()->GetCharacter(CItem::eIGS_FirstPerson))
	{
		menu.expanded = menu.hovered = -1;
		menu.triggerReady = false;
		return;
	}

	const bool click = triggerDown && menu.triggerReady;
	menu.triggerReady = !triggerDown;
	const Quat head = Quat(GetBaseVRTransform(true)) * GetHMDQuat().GetNormalized();
	menu.right = head.GetColumn0();
	menu.up = head.GetColumn2();
	const Matrix34 world = model->GetEntity()->GetWorldTM();
	const QuatT wrist = model->CalcHandFromControllerInWeapon(menu.pointer);
	const Vec3 tip = world.TransformPoint(wrist * GetPointingFingertip(menu.pointer));
	menu.visible = true;

	const int previous = menu.expanded;
	const int previousRow = menu.hovered;
	menu.expanded = menu.hovered = -1;
	float bestDistance = FLT_MAX;
	for (int i = 0; i < (int)menu.controls.size(); ++i)
	{
		auto& control = menu.controls[i];
		const Vec3 anchor = model->GetSlotHelperPos(CItem::eIGS_FirstPerson, control.bone.c_str(), true);
		const Vec3 center = anchor + world.TransformVector(control.offset);
		const char* current = weapon->CurrentAttachment(control.name.c_str());
		control.selected = 0;
		for (int j = 0; current && j < (int)control.options.size(); ++j)
			if (control.options[j].id == current)
				control.selected = j;

		const Vec3 delta = tip - center;
		const int last = i == previous ? (int)control.options.size() : 0;
		const int row = TouchRow(delta.Dot(menu.right), control.rowDirection * delta.Dot(menu.up),
			delta.Dot(head.GetColumn1()), last);
		if (row < -1)
			continue;
		// The open list owns its touch area even where it passes over another slot.
		const float distance = i == previous ? -1.f : delta.GetLengthSquared();
		if (distance < bestDistance)
		{
			menu.expanded = i;
			menu.hovered = row;
			bestDistance = distance;
		}
	}

	if (menu.hovered < 0)
		return;
	const EVRHand hand = menu.pointer ? RIGHT_HAND : LEFT_HAND;
	if (!click)
	{
		if (previous != menu.expanded || previousRow != menu.hovered)
			gXR->GetInput()->SendHapticEvent(hand, 0.018f, 0.18f);
		return;
	}

	const auto& control = menu.controls[menu.expanded];
	const int option = SelectedOption(menu.hovered, control.selected, (int)control.options.size());
	// The engine treats a request for the already installed item as a removal.
	if (option == control.selected)
		return;
	const string command = control.name + "+" + control.options[option].id;
	gXR->GetInput()->SendHapticEvent(hand, 0.04f, 0.4f);
	hud->HandleFSCommand("WeaponAccessory", command.c_str());
}

namespace
{
	ImU32 HudColor(int rgb, int alpha)
	{
		return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, alpha);
	}

	struct RowDepth
	{
		ID3D10Device* device;
		D3D10_VIEWPORT viewport;
	};

	void SetRowDepth(const ImDrawList*, const ImDrawCmd* cmd)
	{
		const auto& row = *static_cast<const RowDepth*>(cmd->UserCallbackData);
		row.device->OMSetDepthStencilState(gVRRenderUtils->ReadOnlyDepth(), 0);
		row.device->RSSetViewports(1, &row.viewport);
	}

	float ProjectDepth(float distance, float nearPlane, float farPlane, float range)
	{
		return range * (farPlane / (farPlane - nearPlane)) * (1.f - nearPlane / distance);
	}

	bool CompatibleTargets(ID3D10View* color, ID3D10View* depth)
	{
		D3D10_TEXTURE2D_DESC desc[2] = {};
		for (int i = 0; i < 2; ++i)
		{
			ComPtr<ID3D10Resource> resource;
			(i ? depth : color)->GetResource(resource.GetAddressOf());
			ComPtr<ID3D10Texture2D> texture;
			if (FAILED(resource.As(&texture)))
				return false;
			texture->GetDesc(&desc[i]);
		}
		return desc[0].Width == desc[1].Width && desc[0].Height == desc[1].Height
			&& desc[0].SampleDesc.Count == desc[1].SampleDesc.Count
			&& desc[0].SampleDesc.Quality == desc[1].SampleDesc.Quality;
	}

	void DrawLabel(ImDrawList& draw, ImFont& font, const char* text, ImVec2 center, float width, float height)
	{
		// Choose a whole-word break that maximizes the legible size. Automatic
		// wrapping can put the closing parenthesis on a third line in Russian.
		auto measure = [&](const char* start, const char* end)
		{
			return font.CalcTextSizeA(1.f, FLT_MAX, 0, start, end).x;
		};
		const char* split = nullptr;
		float size = min(height * 0.62f, width / max(0.01f, measure(text, nullptr)));
		for (const char* space = strchr(text, ' '); space; space = strchr(space + 1, ' '))
		{
			const float longest = max(measure(text, space), measure(space + 1, nullptr));
			const float fit = min(height * 0.43f, width / max(0.01f, longest));
			if (fit > size)
			{
				size = fit;
				split = space;
			}
		}
		auto line = [&](const char* start, const char* end, float y)
		{
			const ImVec2 pos(center.x - 0.5f * size * measure(start, end), y);
			draw.AddText(&font, size, ImVec2(pos.x + 1, pos.y + 1), IM_COL32(0, 0, 0, 190), start, end);
			draw.AddText(&font, size, pos, HudColor(g_pGameCVars->hud_colorText, 255), start, end);
		};
		line(text, split, center.y - (split ? size : size * 0.5f));
		if (split)
			line(split + 1, nullptr, center.y);
	}
}

void VRManager::DrawWeaponAccessories(const CCamera& camera, ImFont* font,
	ID3D10DepthStencilView* depth, float depthRange) const
{
	const auto& menu = m_weaponMenu;
	if (!menu.visible || !font || !m_device || !gVRRenderUtils->ReadOnlyDepth())
		return;
	CPlayer* player = GetLocalPlayer();
	CWeapon* model = player ? player->GetWeapon(menu.model) : nullptr;
	if (!model)
		return;

	// Only the snapshot belongs to this eye's first-person pass. The current
	// scene buffer may contain unrelated depths after full-screen effects.
	ComPtr<ID3D10RenderTargetView> target;
	m_device->OMGetRenderTargets(1, target.GetAddressOf(), nullptr);
	if (!target)
		return;
	const bool useDepth = depth && CompatibleTargets(target.Get(), depth);

	// Use a stand-alone draw list. Do not start a second interactive ImGui frame
	// or consume any input. The backend restores the viewport and depth state.
	ImGui_ImplDX10_NewFrame();
	const UINT width = gEnv->pRenderer->GetWidth(), height = gEnv->pRenderer->GetHeight();
	const float focal = 0.5f * height / tanf(camera.GetFov() * 0.5f);
	const Matrix34 view = camera.GetMatrix().GetInvertedFast();
	const Matrix34 world = model->GetEntity()->GetWorldTM();
	const float nearPlane = DRAW_NEAREST_MIN;
	ImDrawList draw(ImGui::GetDrawListSharedData());
	draw._ResetForNewFrame();
	draw.PushTextureID(font->ContainerAtlas->TexID);
	draw.PushClipRect(ImVec2(0, 0), ImVec2(float(width), float(height)));
	auto project = [&](const Vec3& p)
	{
		return ImVec2(0.5f * width + focal * p.x / p.y, 0.5f * height - focal * p.z / p.y);
	};
	auto setDepth = [&](float distance)
	{
		// Each row faces the eye. A constant viewport depth puts the entire
		// row, including its glyphs and highlights, on the same physical plane.
		if (!useDepth)
			return;
		const float z = ProjectDepth(distance, nearPlane, DRAW_NEAREST_MAX, depthRange);
		RowDepth state{m_device.Get(), {0, 0, width, height, z, z}};
		draw.AddCallback(SetRowDepth, &state, sizeof(state));
	};

	const int line = g_pGameCVars->hud_colorLine;
	const int over = g_pGameCVars->hud_colorOver;
	const ImU32 accent = HudColor(g_pGameCVars->hud_colorText, 220);
	auto anchorOf = [&](const AccessoryControl& control)
	{
		return model->GetSlotHelperPos(CItem::eIGS_FirstPerson, control.bone.c_str(), true);
	};
	for (int i = 0; i < (int)menu.controls.size(); ++i)
	{
		const auto& control = menu.controls[i];
		const Vec3 anchor = anchorOf(control);
		const Vec3 button = anchor + world.TransformVector(control.offset);
		const bool expanded = i == menu.expanded;
		if (!expanded && menu.expanded >= 0)
		{
			const auto& open = menu.controls[menu.expanded];
			const Vec3 offset = button - (anchorOf(open) + world.TransformVector(open.offset));
			const float along = open.rowDirection * offset.Dot(menu.up);
			if (fabsf(offset.Dot(menu.right)) < halfWidth * 2 && along > -rowPitch
				&& along < rowPitch * (open.options.size() + 1))
				continue;
		}

		const Vec3 base = view.TransformPoint(button);
		const Vec3 mount = view.TransformPoint(anchor);
		if (base.y <= nearPlane)
			continue;
		// Stop the connector at the button edge. An open list can cover any
		// mount, so keep the translucent rows free of connectors while browsing.
		if (menu.expanded < 0 && mount.y > nearPlane)
		{
			const ImVec2 from = project(mount), to = project(base);
			const float dx = from.x - to.x, dy = from.y - to.y;
			const float extent = max(fabsf(dx) / halfWidth, fabsf(dy) / halfHeight) * base.y / focal;
			if (extent > 1.f)
			{
				setDepth(mount.y);
				draw.AddLine(from, ImVec2(to.x + dx / extent, to.y + dy / extent), HudColor(line, 220), 2.f);
				draw.AddCircleFilled(from, 0.0035f * focal / mount.y, accent);
			}
		}

		const int last = expanded ? (int)control.options.size() : 0;
		for (int row = 0; row <= last; ++row)
		{
			const Vec3 center = view.TransformPoint(button + menu.up * (control.rowDirection * row * rowPitch));
			if (center.y <= nearPlane)
				continue;
			setDepth(center.y);
			const ImVec2 p = project(center);
			const float pixels = focal / center.y;
			const float w = pixels * halfWidth, h = pixels * halfHeight;
			const ImVec2 lo(p.x - w, p.y - h), hi(p.x + w, p.y + h);
			const bool hot = expanded && row == menu.hovered;
			const bool current = row == control.selected + 1;
			const float stroke = max(1.f, pixels * 0.001f);
			draw.AddRectFilled(lo, hi, hot ? HudColor(over, 180) : HudColor(line, 135));
			draw.AddRect(lo, hi, hot ? HudColor(over, 255) : HudColor(line, 225), 0, 0, stroke);
			if (!row || current)
				draw.AddRectFilled(lo, ImVec2(lo.x + 3.f * stroke, hi.y), accent);
			if (!row)
			{
				const float x = hi.x - 0.009f * pixels;
				const float r = pixels * 0.004f;
				const float dy = control.rowDirection * r * 0.5f;
				draw.AddTriangleFilled(ImVec2(x - r, p.y + dy), ImVec2(x + r, p.y + dy),
					ImVec2(x, p.y - dy), accent);
			}
			int index = row ? row - 1 : control.selected;
			if (!row && control.options[index].id == "NoAttachment" && control.name != "attachment_top")
			{
				index = 1;
				const float x = lo.x + 0.010f * pixels, r = 0.004f * pixels;
				draw.AddLine(ImVec2(x - r, p.y), ImVec2(x + r, p.y), accent, stroke * 1.5f);
				draw.AddLine(ImVec2(x, p.y - r), ImVec2(x, p.y + r), accent, stroke * 1.5f);
			}
			DrawLabel(draw, *font, control.options[index].label.c_str(), p,
				2.f * w - pixels * (row ? 0.012f : 0.028f), 2.f * h);
		}
	}
	draw.PopClipRect();
	draw.PopTextureID();
	if (draw.VtxBuffer.empty())
		return;
	ImDrawData data;
	data.DisplaySize = ImVec2(float(width), float(height));
	data.FramebufferScale = ImVec2(1.f, 1.f);
	data.AddDrawList(&draw);
	data.Valid = true;

	static unsigned loggedDepthModes = 0;
	const unsigned depthMode = useDepth ? 1u : depth ? 2u : 4u;
	if (!(loggedDepthModes & depthMode))
	{
		CryLogAlways("[VR accessories] %ux%u, depth range 0..%.4f, target %s", width, height, depthRange,
			useDepth ? "first-person snapshot" : depth ? "incompatible" : "unavailable");
		loggedDepthModes |= depthMode;
	}
	if (useDepth)
	{
		D3D10StateGuard guard(m_device.Get());
		m_device->OMSetRenderTargets(1, target.GetAddressOf(), depth);
		ImGui_ImplDX10_RenderDrawData(&data);
	}
	else
		ImGui_ImplDX10_RenderDrawData(&data);
}
