#include "StdAfx.h"
#include "VRWeaponEquipment.h"

#include "Player.h"
#include "VRManager.h"
#include "Weapon.h"

void VRWeaponEquipment::Equip(int side, CWeapon& weapon)
{
	if (side < 0 || side >= 2 || m_weapons[side] || FindHand(weapon.GetEntityId()) >= 0)
		return;
	m_weapons[side] = weapon.GetEntityId();
	weapon.OnVREquipmentChanged();
}

void VRWeaponEquipment::Unequip(int side, CWeapon* weapon)
{
	if (side < 0 || side >= 2 || !m_weapons[side])
		return;
	const EntityId weaponId = m_weapons[side];
	m_weapons[side] = 0;
	if (weapon && weapon->GetEntityId() == weaponId)
		weapon->OnVREquipmentChanged();
}

int VRWeaponEquipment::GetHand(CPlayer* player, EntityId weaponId) const
{
	const int side = FindHand(weaponId);
	return side >= 0 && GetHeldWeapon(player, side) ? side : -1;
}

CWeapon* VRWeaponEquipment::GetHeldWeapon(CPlayer* player, int side) const
{
	CWeapon* weapon = player && GetWeapon(side) ? player->GetWeapon(GetWeapon(side)) : nullptr;
	if (!weapon || weapon->GetOwnerId() != player->GetEntityId() || !weapon->IsSelected()
		|| !gVR->UsesIndependentPistolGrip(*weapon))
		return nullptr;
	const EntityId currentId = player->GetCurrentItemId();
	return currentId && (weapon->GetEntityId() == currentId || weapon->GetDualWieldMasterId() == currentId) ? weapon : nullptr;
}
