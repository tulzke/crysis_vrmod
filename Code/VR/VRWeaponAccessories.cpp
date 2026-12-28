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
#include <fstream>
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
		if (name == "attachment_bottom_02" || name == "attachment_bottom_LAM")
			return Vec3(hand ? 0.045f : -0.045f, 0, -0.06f);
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

	// CryPak can refuse a second OpenArchive on the mounted language pack.
	// Retail packs store this XML verbatim. Read only that entry from the
	// classic ZIP directory, without extracting files or changing the mount.
	bool ReadStoredMessages(const char* language, std::vector<char>& xml)
	{
		constexpr char entry[] = "Languages/game_text_messages.xml";
		if (!*language || strspn(language, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != strlen(language))
			return false;
		std::ifstream pak(std::string("Game/Localized/") + language + ".pak", std::ios::binary);
		char end[22];
		if (!pak.seekg(-22, std::ios::end).read(end, sizeof(end)) || memcmp(end, "PK\x05\x06", 4))
			return false;
		// ZIP integers are little-endian and may be unaligned.
		const auto u16 = [](const char* p) { uint16 v; memcpy(&v, p, sizeof(v)); return v; };
		const auto u32 = [](const char* p) { uint32 v; memcpy(&v, p, sizeof(v)); return v; };
		const uint32 bytes = u32(end + 12);
		if (!bytes || bytes > 16 * 1024 * 1024)
			return false;
		std::vector<char> directory(bytes);
		if (!pak.seekg(u32(end + 16)).read(directory.data(), bytes))
			return false;
		for (size_t pos = 0; pos + 46 <= bytes; )
		{
			const char* header = directory.data() + pos;
			if (memcmp(header, "PK\x01\x02", 4))
				return false;
			const uint16 nameSize = u16(header + 28);
			pos += 46 + nameSize + u16(header + 30) + u16(header + 32);
			if (pos > bytes || nameSize != sizeof(entry) - 1 || strnicmp(header + 46, entry, nameSize))
				continue;
			const uint32 size = u32(header + 24);
			if (!size || size > 8 * 1024 * 1024 || u16(header + 10) != 0 || size != u32(header + 20))
				return false;
			char local[30];
			if (!pak.seekg(u32(header + 42)).read(local, sizeof(local)) || memcmp(local, "PK\x03\x04", 4))
				return false;
			pak.seekg(u16(local + 26) + u16(local + 28), std::ios::cur);
			xml.assign(size + 1, 0);
			return !!pak.read(xml.data(), size);
		}
		return false;
	}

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
		if (!ReadGameMessages(language, xml) && !ReadStoredMessages(language, xml))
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

Vec3 VRManager::AccessoryControl::Anchor(CWeapon& model) const
{
	const int slot = CItem::eIGS_FirstPerson;
	IEntity* entity = model.GetEntity();
	ICharacterInstance* fp = entity->GetCharacter(slot);
	ISkeletonPose* pose = fp ? fp->GetISkeletonPose() : nullptr;
	if (pose && parent >= 0 && parent < pose->GetJointCount())
		return entity->GetSlotWorldTM(slot).TransformPoint(pose->GetAbsJointByID(parent) * mount);
	return model.GetSlotHelperPos(slot, bone.c_str(), true);
}

void VRManager::SampleWeaponMounts()
{
	auto& menu = m_weaponMenu;
	if (!menu.mountPose)
		return;

	// Idle animations park unused helpers behind the player. Sample the stock
	// modification pose on a separate character so the tracked gun never moves.
	// While the clip streams in, the skeleton's bind pose already gives us
	// stable anchors (also used for joints with no track in the modify clip).
	IAnimationSet* animations = menu.mountPose->GetIAnimationSet();
	if (animations && SampleGripAnimation(*menu.mountPose, 0.95f))
	{
		if (!(animations->GetAnimationFlags(menu.mountAnimation) & CA_ASSET_LOADED))
			return;
		ISkeletonPose* pose = menu.mountPose->GetISkeletonPose();
		for (auto& control : menu.controls)
		{
			const int joint = pose->GetJointIDByName(control.bone.c_str());
			if (joint >= 0 && control.parent >= 0 && pose->GetParentIDByID(joint) == control.parent)
				control.mount = pose->GetRelJointByID(joint).t;
		}
	}
	menu.mountPose = nullptr;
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

	ICharacterInstance* fp = model->GetEntity()->GetCharacter(CItem::eIGS_FirstPerson);
	ISkeletonPose* skeleton = fp ? fp->GetISkeletonPose() : nullptr;
	if (!skeleton || IsHoldingGrenade(1 - hand))
		return false;

	if (!IsWeaponHeldOnlyByOffHand(model->GetEntityId()))
		DetachOffHandFromWeapon();
	CancelManualReload();

	auto& menu = m_weaponMenu;
	menu = WeaponMenu{};
	menu.weapon = weapon.GetEntityId();
	menu.model = model->GetEntityId();
	menu.pointer = 1 - hand;
	GetPointingHandJoints(menu.pointer, menu.fingers);
	if (weapon.IsDualWieldMaster())
		menu.hidden = menu.model == menu.weapon ? weapon.GetDualWieldSlaveId() : menu.weapon;
	string layout;
	for (const auto& slot : slots)
	{
		AccessoryControl control;
		control.name = slot.name;
		control.bone = slot.bone;
		// The left SOCOM has no inspection clip and its silencer helper is
		// at the body origin in the bind pose. Both pistols have a muzzle.
		if (slot.name == "silencer_attach_socom" && skeleton->GetJointIDByName("weapon_term") >= 0)
			control.bone = "weapon_term";
		const int joint = skeleton->GetJointIDByName(control.bone.c_str());
		if (joint >= 0)
		{
			control.parent = skeleton->GetParentIDByID(joint);
			control.mount = skeleton->GetDefaultRelJointByID(joint).t;
		}
		control.rowDirection = RowDirection(slot.name);
		control.offset = ControlOffset(slot, menu.pointer);
		layout += " ";
		layout += slot.name;
		layout += "[";
		for (const auto& option : slot.options)
		{
			control.options.push_back({option.id, AccessoryLabel(option)});
			if (control.options.size() > 1)
				layout += ",";
			layout += option.id;
		}
		layout += "]";
		menu.controls.push_back(std::move(control));
	}
	CryLogAlways("[VR accessories] %s slots:%s", weapon.GetEntity()->GetClass()->GetName(), layout.c_str());
	const char* path = fp->GetFilePath();
	if (path && *path)
		menu.mountPose = gEnv->pCharacterManager->CreateInstance(path);
	if (menu.mountPose)
	{
		for (const char* clip : {"enter_modify_right_01", "enter_modify_left_01", "enter_modify_01"})
		{
			if (StartGripAnimation(*menu.mountPose, clip) > 0.f)
			{
				menu.mountAnimation = menu.mountPose->GetIAnimationSet()->GetAnimIDByName(clip);
				break;
			}
		}
		if (menu.mountAnimation < 0)
			menu.mountPose = nullptr;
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

void VRManager::UpdateWeaponAccessories(bool visible, bool inputValid, bool triggerDown)
{
	auto& menu = m_weaponMenu;
	menu.visible = false;
	CHUD* hud = g_pGame->GetHUD();
	if (!visible || !gXR->ArePosesValid() || !hud || hud->GetModalHUD() != hud->GetWeaponMenu())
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

	SampleWeaponMounts();
	// Losing the free controller or its trigger must not hide the controls on
	// the gun. Require a release after tracking resumes to avoid a stray click.
	const bool click = inputValid && triggerDown && menu.triggerReady;
	menu.triggerReady = inputValid && !triggerDown;
	const Quat head = Quat(GetBaseVRTransform(true)) * GetHMDQuat().GetNormalized();
	menu.right = head.GetColumn0();
	menu.up = head.GetColumn2();
	const Matrix34 world = model->GetEntity()->GetWorldTM();
	if (gXR->GetInput()->HasControllerPose(menu.pointer))
	{
		menu.wrist = world * Matrix34(model->CalcHandFromControllerInWeapon(menu.pointer));
		menu.handValid = true;
	}
	menu.visible = true;

	const int previous = menu.expanded;
	const int previousRow = menu.hovered;
	menu.expanded = menu.hovered = -1;
	const Vec3 tip = menu.wrist.TransformPoint(menu.fingers[1][3]);
	float bestDistance = FLT_MAX;
	for (int i = 0; i < (int)menu.controls.size(); ++i)
	{
		auto& control = menu.controls[i];
		const Vec3 anchor = control.Anchor(*model);
		const Vec3 center = anchor + world.TransformVector(control.offset);
		const char* current = weapon->CurrentAttachment(control.name.c_str());
		control.selected = 0;
		for (int j = 0; current && j < (int)control.options.size(); ++j)
			if (!stricmp(control.options[j].id.c_str(), current))
				control.selected = j;

		if (!inputValid)
			continue;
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

	void BindRowHand(const ImDrawList*, const ImDrawCmd* cmd)
	{
		gVRRenderUtils->BindWeaponHand(*static_cast<const WeaponHandMask*>(cmd->UserCallbackData));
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

void VRManager::DrawWeaponAccessories(ID3D10Texture2D* eye, const CCamera& camera, ImFont* font) const
{
	const auto& menu = m_weaponMenu;
	if (!menu.visible || !eye || !font || !m_device)
		return;
	CPlayer* player = GetLocalPlayer();
	CWeapon* model = player ? player->GetWeapon(menu.model) : nullptr;
	if (!model)
		return;

	// Use a stand-alone draw list. Do not start a second interactive ImGui frame
	// or consume any input. The backend restores the viewport and depth state.
	ImGui_ImplDX10_NewFrame();
	D3D10_TEXTURE2D_DESC desc;
	eye->GetDesc(&desc);
	const UINT width = desc.Width, height = desc.Height;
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
	// Both eye passes use the same tracked wrist and finger pose as TouchRow.
	// Each row gets its own finite ray length, including text and highlights.
	WeaponHandMask mask;
	mask.projection = Vec4(0.5f * width, 0.5f * height, 1.f / focal, 0.f);
	const Matrix34 wrist = view * menu.wrist;
	mask.wrist = Vec4(wrist.GetTranslation(), 0.027f);
	constexpr float radii[] = {0.018f, 0.012f, 0.0105f, 0.009f};
	for (int finger = 0; finger < 5; ++finger)
		for (int i = 0; i < 4; ++i)
			mask.fingers[finger][i] = Vec4(wrist.TransformPoint(menu.fingers[finger][i]), radii[i]);
	auto setDepth = [&](float distance)
	{
		if (!menu.handValid)
			return;
		mask.projection.w = distance;
		draw.AddCallback(BindRowHand, &mask, sizeof(mask));
	};

	const int line = g_pGameCVars->hud_colorLine;
	const int over = g_pGameCVars->hud_colorOver;
	const ImU32 accent = HudColor(g_pGameCVars->hud_colorText, 220);
	for (int i = 0; i < (int)menu.controls.size(); ++i)
	{
		const auto& control = menu.controls[i];
		const Vec3 anchor = control.Anchor(*model);
		const Vec3 button = anchor + world.TransformVector(control.offset);
		const bool expanded = i == menu.expanded;
		if (!expanded && menu.expanded >= 0)
		{
			const auto& open = menu.controls[menu.expanded];
			const Vec3 offset = button - (open.Anchor(*model) + world.TransformVector(open.offset));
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

	ComPtr<ID3D10RenderTargetView> target;
	CHECK_D3D10(m_device->CreateRenderTargetView(eye, nullptr, target.GetAddressOf()));
	if (!target)
		return;
	// The DX10 backend leaves the render target and pixel constant buffer to us.
	D3D10StateGuard guard(m_device.Get());
	m_device->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
	ImGui_ImplDX10_RenderDrawData(&data);
}
