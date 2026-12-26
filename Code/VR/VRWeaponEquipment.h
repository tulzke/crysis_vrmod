#pragma once

// Tracks the weapon assigned to each hand independently of CryEngine's selected item.
class CWeapon;
class CPlayer;

class VRWeaponEquipment
{
public:
	EntityId GetWeapon(int side) const { return side >= 0 && side < 2 ? m_weapons[side] : 0; }
	int GetHand(CPlayer* player, EntityId weaponId) const;
	bool IsEquipped(CPlayer* player, EntityId weaponId) const { return GetHand(player, weaponId) >= 0; }
	bool HasWeapon() const { return m_weapons[0] || m_weapons[1]; }
	CWeapon* GetHeldWeapon(CPlayer* player, int side) const;
	void Equip(int side, CWeapon& weapon);
	void Unequip(int side, CWeapon* weapon);

private:
	int FindHand(EntityId weaponId) const
	{
		for (int side = 0; weaponId && side < 2; ++side)
			if (m_weapons[side] == weaponId)
				return side;
		return -1;
	}
	EntityId m_weapons[2] = {};
};
