// -------------------------------------------------------------------------
// Crytek Source File.
// Copyright (C) Crytek GmbH, 2001-2008.
// -------------------------------------------------------------------------
#include "StdAfx.h"

#include "HUD.h"
#include "Weapon.h"
#include "VR/VRManager.h"

//-----------------------------------------------------------------------------------------------------

void CHUD::LoadWeaponAccessories(XmlNodeRef weaponXmlNode)
{
	if(weaponXmlNode)
	{
		TMapWeaponAccessoriesHelperOffsets mapWeaponAccessoriesHelpersOffsets;

		int iNumChildren = weaponXmlNode->getChildCount();
		for(int iChild=0; iChild<iNumChildren; iChild++)
		{
			XmlNodeRef helperXmlNode = weaponXmlNode->getChild(iChild);
			SWeaponAccessoriesHelpersOffsets offsets;
			offsets.iX = atoi(helperXmlNode->getAttr("X"));
			offsets.iY = atoi(helperXmlNode->getAttr("Y"));
			mapWeaponAccessoriesHelpersOffsets.insert(std::make_pair(helperXmlNode->getTag(),offsets));
		}

		m_mapWeaponAccessoriesHelpersOffsets.insert(std::make_pair(weaponXmlNode->getTag(),mapWeaponAccessoriesHelpersOffsets));
	}
}

//-----------------------------------------------------------------------------------------------------

void CHUD::LoadWeaponsAccessories()
{
	XmlNodeRef weaponAccessoriesXmlNode = GetISystem()->LoadXmlFile("Libs/UI/WeaponAccessories.xml");
	if(weaponAccessoriesXmlNode)
	{
		int iNumChildren = weaponAccessoriesXmlNode->getChildCount();
		for(int iChild=0; iChild<iNumChildren; iChild++)
		{
			LoadWeaponAccessories(weaponAccessoriesXmlNode->getChild(iChild));
		}
	}
}

//-----------------------------------------------------------------------------------------------------

void CHUD::AdjustWeaponAccessory(const char *szWeapon,const char *szHelper,Vec3 *pvScreenSpace)
{
	std::map<string,TMapWeaponAccessoriesHelperOffsets>::iterator iter1 = m_mapWeaponAccessoriesHelpersOffsets.find(szWeapon);
	if(iter1 != m_mapWeaponAccessoriesHelpersOffsets.end())
	{
		TMapWeaponAccessoriesHelperOffsets::iterator iter2 = (*iter1).second.find(szHelper);
		if(iter2 != (*iter1).second.end())
		{
			pvScreenSpace->x += ((*iter2).second).iX;
			pvScreenSpace->y += ((*iter2).second).iY;
		}
	}
}

//-----------------------------------------------------------------------------------------------------

namespace
{
	// Both presentations must offer the same choices, including the stock sights.
	std::vector<CHUD::SWeaponAccessorySlot> GetAccessorySlots(CWeapon& weapon)
	{
		std::vector<CHUD::SWeaponAccessorySlot> slots;
		std::vector<string> attachments;
		for (const auto& helper : weapon.GetAttachmentHelpers())
		{
			if (helper.slot != CItem::eIGS_FirstPerson)
				continue;

			attachments.clear();
			weapon.GetAttachmentsAtHelper(helper.name, attachments);
			// A picked-up weapon may already carry an accessory which has no
			// separate inventory entry. Keep it selectable and removable.
			if (const char* current = weapon.CurrentAttachment(helper.name))
			{
				const auto installed = [current](const string& id) { return !stricmp(id.c_str(), current); };
				if (*current && std::none_of(attachments.begin(), attachments.end(), installed))
					attachments.push_back(current);
			}
			if (attachments.empty())
				continue;

			CHUD::SWeaponAccessorySlot slot;
			slot.name = helper.name.c_str();
			slot.bone = helper.bone.c_str();
			if (slot.name != "magazine" && slot.name != "attachment_front"
				&& slot.name != "energy_source_helper" && slot.name != "shell_grenade")
				slot.options.push_back({"NoAttachment", slot.name == "attachment_top" ? "@IronSight" : "@NoAttachment"});

			for (const string& id : attachments)
				if (id != "GrenadeShell")
					slot.options.push_back({id, string("@") + id});
			if (slot.options.size() > 1)
				slots.push_back(std::move(slot));
		}
		return slots;
	}
}

bool CHUD::WeaponHasAttachments()
{
	CWeapon* weapon = GetCurrentWeapon();
	return weapon && !GetAccessorySlots(*weapon).empty();
}

bool CHUD::UpdateWeaponAccessoriesScreen()
{
	CWeapon* weapon = GetCurrentWeapon();
	if (!weapon)
		return false;
	const auto slots = GetAccessorySlots(*weapon);
	if (slots.empty())
		return false;
	if (gVR->BeginWeaponAccessories(*weapon, slots))
		return true;

	m_animWeaponAccessories.Invoke("clearAllSlotButtons");
	for (const auto& slot : slots)
	{
		const char* helper = slot.name.c_str();
		SFlashVarValue args[3] = {helper, "", ""};
		m_animWeaponAccessories.Invoke("addSlotButton", args, 3);
		const string control = string("Root.slot_") + slot.name;
		const string token = string("hud.WS") + slot.name;
		m_animWeaponAccessories.AddVariable(control.c_str(), "_x", (token + "X").c_str(), 1.f, 0.f);
		m_animWeaponAccessories.AddVariable(control.c_str(), "_y", (token + "Y").c_str(), 1.f, 0.f);

		const char* current = weapon->CurrentAttachment(helper);
		int selected = 0;
		for (int i = 0; i < (int)slot.options.size(); ++i)
		{
			const auto& option = slot.options[i];
			SFlashVarValue button[3] = {helper, option.label.c_str(), option.id.c_str()};
			m_animWeaponAccessories.Invoke("addSlotButton", button, 3);
			if (current && option.id == current)
				selected = i;
		}
		SFlashVarValue selection[2] = {helper, selected};
		m_animWeaponAccessories.Invoke("selectSlotButton", selection, 2);
	}
	m_animWeaponAccessories.GetFlashPlayer()->Advance(0.25f);
	return true;
}

//-----------------------------------------------------------------------------------------------------

