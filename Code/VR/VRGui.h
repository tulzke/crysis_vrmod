#pragma once

struct ImFont;
struct ID3D10Device;

class VRGui
{
public:
    void Init(ID3D10Device* device);
    void Shutdown();

    void SetScale(float scale);
    void ClickedNoFocus();

    void Render(bool binocularDot);
    ImFont* GetWeaponMenuFont() const { return m_fontH1; }

private:
    void SetupStyle(float scale);
    void ReloadFonts(float scale);
    void Draw();

    void DrawSettingsMenu();
    void DrawManualWindow();

    void LoadManualSections();

    void CloseSettingsMenu();

    ImFont* LoadFont(const char* filename, float x, const unsigned short* ranges = nullptr);

    float m_currentScale = 0.0f;
    bool m_settingsMenuOpen = false;
    bool m_manualWindowOpen = false;
    float m_vrResolutionScale = 0;
    int m_viewDistancePercent = 0;

    ImFont* m_fontText = nullptr;
    ImFont* m_fontH1 = nullptr;
    ImFont* m_fontH2 = nullptr;
    ImFont* m_fontH3 = nullptr;

    struct ManualSection
    {
        CryStringLocal filename;
        CryStringLocal name;
        std::vector<char> content;
    };
    std::vector<ManualSection> m_manualSections;
    int m_currentManualSection = 0;
};
