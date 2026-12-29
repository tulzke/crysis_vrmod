#pragma once
#include "Cry_Camera.h"
#include "VRGui.h"
#include "HUD/HUD.h"
#include "Menus/FlashMenuObject.h"
#include "Hooks.h"

struct IDXGISwapChain;
struct ID3D10Texture2D;
class CWeapon;

struct ScopeProjection
{
	static constexpr float Field = 0.22f;
	float zoom = 3.5f;
	bool sniper = false;
	float range = 0.f;
	Matrix34 frame = Matrix34(IDENTITY); // Origin at the reticle, Y along the sight line.
	Vec3 rear = Vec3(ZERO);              // Eyepiece opening in reticle coordinates.
	float rearRadius = 0.f;
	float radius = 0.f;
	CCamera camera;
	Vec2i captureSize = Vec2i(0, 0);
	Vec4 bounds[2]; // Left, top, right, bottom in normalized eye coordinates.
	bool visible[2] = {};
};

enum VRRenderMode
{
	RM_VR,
	RM_2D,
	RM_3D,
	RM_BINOCULARS,
};

class VRRenderer : public CHUD::IHUDListener
{
	typedef void (FASTCALL *SystemRenderFunc)(ISystem* system);

public:
	void Init();
	void Shutdown();

	void Render(SystemRenderFunc renderFunc, ISystem *pSystem);
	bool OnPrePresent(IDXGISwapChain* swapChain);
	void OnPostPresent();

	const CCamera& GetCurrentViewCamera() const;
	void ProjectToScreenPlayerCam(float ptx, float pty, float ptz, float* sx, float* sy, float* sz);

	void SetDesiredWindowSize(int width, int height);
	Vec2i GetWindowSize() const;
	void ChangeRenderResolution(int width, int height);

	bool ShouldRenderVR() const;
	VRRenderMode GetRenderMode() const;

	void OnBinoculars(bool bShown) override { m_binocularsActive = bShown; }

	bool ShouldIgnoreWindowSizeChanges() const { return m_ignoreWindowSizeChanges || SAFE_MENU_FUNC_RET(IsLoadingScreenActive()); }

	bool ShouldRenderShadowMaps() const { return m_currentEye <= 0; }
	bool UsesScopeLens(CWeapon& weapon) const;

	bool AreBinocularsActive() const { return m_binocularsActive; }
	void GuiClickedUnfocussed() { m_gui.ClickedNoFocus(); }

private:
	VRGui m_gui;
	CCamera m_originalViewCamera;
	bool m_viewCamOverridden = false;
	bool m_binocularsActive = false;
	bool m_ignoreWindowSizeChanges = false;
	int m_windowWidth = 0;
	int m_windowHeight = 0;
	bool m_didRenderThisFrame = false;
	int64 m_lastPresentCallTime = 0;
	int m_currentEye = -1;
	float m_imguiScale = 1.f;
	ScopeProjection m_scope;
	int m_scopeLod = 0;
	IStatObj* m_scopeModel = nullptr;
	Vec3 m_scopeCenter = Vec3(ZERO);
	bool m_scopeActive = false;
	int m_savedSunShadowCache = -1; // No override outside the optical pass sequence.
	void UpdateScopeShadows(bool active);
	CWeapon* PrepareScope();
	bool RenderScope(CWeapon& weapon, SystemRenderFunc renderFunc, ISystem* pSystem);
	void RenderWorld(CCamera& camera, SystemRenderFunc renderFunc, ISystem* pSystem, bool drawHelpers);

	ID3D10Texture2D* RenderSingleEye(int eye, SystemRenderFunc renderFunc, ISystem* pSystem, CCamera& eyeCam);
	void DrawCrosshair();

	void UpdateShaderParamsForReflexSight();

	void RenderImGui();
	void DrawImGui();
};

extern VRRenderer* gVRRenderer;
