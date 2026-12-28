#include "StdAfx.h"
#include "VRManager.h"

#include "Game.h"
#include "GameCVars.h"
#include "HandPoses.h"
#include "IFont.h"
#include "IRenderAuxGeom.h"
#include "IUIDraw.h"
#include "OpenXRRuntime.h"
#include "Player.h"
#include "VRRenderer.h"
#include "Weapon.h"

namespace
{
	// Metres in a plane facing the headset. Row zero is the cycle button.
	constexpr float halfWidth = 0.058f;
	constexpr float halfHeight = 0.017f;
	constexpr float rowPitch = 0.039f;
	constexpr float touchDepth = 0.035f;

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
		control.offset = ControlOffset(slot, menu.pointer);
		for (const auto& option : slot.options)
		{
			const wchar_t* label = g_pGame->GetHUD()->LocalizeWithParams(option.label.c_str(), false);
			if (!*label)
				label = g_pGame->GetHUD()->LocalizeWithParams(option.id.c_str(), false);
			control.options.push_back({option.id, label});
		}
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
		const int row = TouchRow(delta.Dot(menu.right), -delta.Dot(menu.up), delta.Dot(head.GetColumn1()), last);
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

void VRManager::DrawWeaponAccessories(const CCamera& camera) const
{
	const auto& menu = m_weaponMenu;
	if (!menu.visible)
		return;
	CPlayer* player = GetLocalPlayer();
	CWeapon* model = player ? player->GetWeapon(menu.model) : nullptr;
	if (!model)
		return;

	IRenderer* renderer = gEnv->pRenderer;
	IRenderAuxGeom* geom = renderer->GetIRenderAuxGeom();
	IFFont* font = gEnv->pCryFont->GetFont("default");
	IUIDraw* ui = g_pGame->GetIGameFramework()->GetIUIDraw();
	if (!geom || !font || !ui)
		return;

	const auto previous = geom->GetRenderFlags();
	SAuxGeomRenderFlags flags;
	flags.SetMode2D3DFlag(e_Mode3D);
	flags.SetDepthTestFlag(e_DepthTestOff);
	flags.SetDepthWriteFlag(e_DepthWriteOff);
	flags.SetCullMode(e_CullModeNone);
	flags.SetAlphaBlendMode(e_AlphaBlended);
	geom->SetRenderFlags(flags);

	const int rgb = g_pGameCVars->hud_colorLine;
	const ColorB accent((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
	const ColorB panel(8, 24, 32, 225), highlight(163, 238, 255), ink(6, 26, 34);
	const Vec3& right = menu.right;
	const Vec3& up = menu.up;
	auto rectangle = [&](const Vec3& center, float w, float h, const ColorB& color)
	{
		const Vec3 r = right * w, u = up * h;
		const Vec3 corners[] = {center - r - u, center - r + u, center + r + u, center + r - u};
		const uint16 indices[] = {0, 1, 2, 0, 2, 3};
		geom->DrawTriangles(corners, 4, indices, 6, color);
	};

	struct Caption { Vec3 position; const wchar_t* text; bool hot; };
	std::vector<Caption> captions;
	// The first-person model may have moved in PostUpdateView since the input sample.
	const Matrix34 world = model->GetEntity()->GetWorldTM();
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
		// Avoid drawing other labels through the expanded list.
		if (!expanded && menu.expanded >= 0)
		{
			const auto& open = menu.controls[menu.expanded];
			const Vec3 offset = button - (anchorOf(open) + world.TransformVector(open.offset));
			const float down = -offset.Dot(up);
			if (fabsf(offset.Dot(right)) < halfWidth * 2 && down > -rowPitch
				&& down < rowPitch * (open.options.size() + 1))
				continue;
		}
		geom->DrawLine(anchor, accent, button, accent, 2.f);
		geom->DrawSphere(anchor, 0.0035f, accent, false);
		const int last = expanded ? (int)control.options.size() : 0;
		for (int row = 0; row <= last; ++row)
		{
			const Vec3 center = button - up * (row * rowPitch);
			const bool hot = expanded && row == menu.hovered;
			const bool current = row == control.selected + 1;
			const ColorB edge = hot ? ink : accent;
			rectangle(center, halfWidth, halfHeight, hot ? highlight : panel);
			if (!row || current)
				rectangle(center - right * (halfWidth - 0.002f), 0.002f, halfHeight, edge);
			if (!row)
			{
				const Vec3 arrow = center + right * (halfWidth - 0.009f);
				const Vec3 left = arrow - right * 0.004f + up * 0.002f;
				const Vec3 tip = arrow - up * 0.002f;
				geom->DrawTriangle(left, edge, tip, edge, left + right * 0.008f, edge);
			}
			int index = row ? row - 1 : control.selected;
			// An empty mount is more useful if the button names what can be fitted.
			if (!row && control.options[index].id == "NoAttachment" && control.name != "attachment_top")
			{
				index = 1;
				const Vec3 plus = center - right * (halfWidth - 0.010f);
				rectangle(plus, 0.004f, 0.0008f, edge);
				rectangle(plus, 0.0008f, 0.004f, edge);
			}
			captions.push_back({center, control.options[index].label.c_str(), hot});
		}
	}
	geom->Flush();
	geom->SetRenderFlags(previous);

	// Like HUD tag names, use the game's Unicode font in real pixels. The two
	// eyes have separate cameras and share the same world-space touch targets.
	const float screenX = renderer->GetWidth() * 0.5f, screenY = renderer->GetHeight() * 0.5f;
	const float focal = screenY / tanf(camera.GetFov() * 0.5f);
	const Matrix34 view = camera.GetMatrix().GetInvertedFast();
	const vector2f oldSize = font->GetSize();
	const bool realPixels = font->UsingRealPixels(), sameSize = font->GetSameSize();
	ui->PreRender();
	font->UseRealPixels(true);
	font->SetSameSize(false);
	for (const auto& caption : captions)
	{
		const Vec3 pos = view.TransformPoint(caption.position);
		if (pos.y <= camera.GetNearPlane())
			continue;
		const float pixels = focal / pos.y;
		const float size = pixels * 0.019f;
		font->SetSize(vector2f(size, size));
		vector2f dim = font->GetTextSizeW(caption.text);
		const float width = pixels * (2 * halfWidth - 0.028f);
		if (dim.x > width)
		{
			const float fit = size * width / dim.x;
			font->SetSize(vector2f(fit, fit));
			dim = font->GetTextSizeW(caption.text);
		}
		font->SetColor(caption.hot ? ColorF(0.02f, 0.08f, 0.1f, 1.f) : ColorF(1.f, 1.f, 1.f, 1.f));
		font->DrawStringW(screenX + pos.x * pixels - dim.x * 0.5f,
			screenY - pos.z * pixels - dim.y * 0.5f, caption.text);
	}
	font->SetColor(ColorF(1.f, 1.f, 1.f, 1.f));
	font->SetSize(oldSize);
	font->SetSameSize(sameSize);
	font->UseRealPixels(realPixels);
	ui->PostRender();
}
