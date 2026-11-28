#pragma once

#define DEBUG_GUI 0

#include "../vendor/encoding/encoding.h"

#include "imguiwrapper.h"
#include "uisettings.h"

#include "widget.h"
#include "widgets/layout.h"
#include "widgets/label.h"
#include "widgets/button.h"
#include "widgets/image.h"
#include "widgets/progressbar.h"
#include "widgets/scrollpanel.h"
#include "widgets/listbox.h"
#include "widgets/editbox.h"

#include "samp_widgets/keyboard.h"
#include "samp_widgets/splashscreen.h"
#include "samp_widgets/chat.h"
#include "samp_widgets/spawn.h"
#include "samp_widgets/buttonpanel.h"
#include "samp_widgets/passengerbutton.h"
#include "samp_widgets/jumpbutton.h"
#include "samp_widgets/tablistmx.h"
#include "samp_widgets/central.h"
#include "samp_widgets/moderncontrols.h"
#include "samp_widgets/controlsselector.h"
#include "samp_widgets/playertablist.h"
#include "samp_widgets/voicebutton.h"
#include "samp_widgets/weaponbar.h"
#include "samp_widgets/hud.h"
#include "samp_widgets/vehhud.h"
#include "samp_widgets/inventory.h"
#include "samp_widgets/worldmap.h"
#include "samp_widgets/provador.h"
#include "samp_widgets/jobs.h"
#include "samp_widgets/orgpanel.h"
#include "samp_widgets/maximomenu.h"
#include "samp_widgets/maximoos.h"
#include "samp_widgets/phone.h"
#include "samp_widgets/celofs.h"
#include "samp_widgets/maskofs.h"

#include "samp_widgets/dialogs/dialog.h"

#include "..//vendor/raknet/SingleProducerConsumer.h"

#pragma pack(push, 1)
struct BUFFERED_COMMAND_TEXTDRAW
{
    uint16_t textdrawId;
};
#pragma pack(pop)

class UI : public Widget, public ImGuiWrapper
{
public:
	UI(const ImVec2& display_size, const std::string& font_path);

	bool initialize() override;
	void render() override;
	void shutdown() override;

	SplashScreen* splashscreen() const { return m_splashScreen; }
	Chat* chat() const { return m_chat; }
	Spawn* spawn() const { return m_spawn; }
	Keyboard* keyboard() const { return m_keyboard; }
	Dialog* dialog() const { return m_dialog; }
	ButtonPanel* buttonpanel() const { return m_buttonPanel; }
	PlayerTabList* playertablist() const { return m_playerTabList; }
	VoiceButton* voicebutton() const { return m_voiceButton; }
	WeaponBar* weaponbar() const { return m_weaponBar; }
	PassengerButton* passengerbutton() const { return m_passengerButton; }
	JumpButton* jumpbutton() const { return m_jumpButton; }
	ModernControls* moderncontrols() const { return m_modernControls; }
	ControlsSelector* controlsselector() const { return m_controlsSelector; }
	HudInfo* hud() const { return m_hud; }
	MaximoMenu* maximomenu() const { return m_maximoMenu; }
	MaximoOSWidget* maximoos() const { return m_maximoOS; }

	static const ImColor fixcolor(uint32_t color) {
		return ImColor(
			(int)((color & 0xFF000000) >> 24),
			(int)((color & 0x00FF0000) >> 16),
			(int)((color & 0x0000FF00) >> 8));
	}

	float ScaleX(float x) {
		return x * displaySize().x * (1.0f / 1920.0f);
	}

	float ScaleY(float y) {
		return y * displaySize().y * (1.0f / 1080.0f);
	}

	float GetFontSize() {
		return UISettings::fontSize();
	}

	virtual void touchEvent(const ImVec2& pos, TouchType type) override;

	bool OnTouchEvent(int type, bool multi, int x, int y);

    void renderDebug();

    void ProcessPushedTextdraws();
    void PushToBufferedQueueTextDrawPressed(uint16_t textdrawId);

protected:
	void drawList() override;

private:
	Keyboard* m_keyboard;
	SplashScreen* m_splashScreen;
	Chat* m_chat;
	Spawn* m_spawn;
	Dialog* m_dialog;
	ButtonPanel* m_buttonPanel;
	PlayerTabList* m_playerTabList;
	VoiceButton* m_voiceButton;
	WeaponBar* m_weaponBar;
	PassengerButton* m_passengerButton;
	JumpButton* m_jumpButton = nullptr;
	TabListMX* m_tabListMX = nullptr;
	CentralUI* m_central = nullptr;
	ModernControls* m_modernControls = nullptr;
	ControlsSelector* m_controlsSelector = nullptr;
	HudInfo* m_hud = nullptr;
	VehHudWidget* m_vehHud = nullptr;
	MaximoMenu* m_maximoMenu = nullptr;
	MaximoOSWidget* m_maximoOS = nullptr;
	PhoneWidget* m_phone = nullptr;
	InventoryUI* m_inventory = nullptr;
	WorldMapWidget* m_worldmap = nullptr;
	Provador* m_provador = nullptr;
	JobsUI* m_jobs = nullptr;
	OrgPanelWidget* m_orgpanel = nullptr;      // Gerenciador de Grupo (/grupo)
	CelOfsPanel* m_celofs = nullptr;
	MaskOfsPanel* m_maskofs = nullptr;
	Label* label;
    Label* label2;
    Label* label3;
    Label* label4;

	bool m_bNeedClearMousePos = false;

    DataStructures::SingleProducerConsumer<BUFFERED_COMMAND_TEXTDRAW> m_BufferedCommandTextdraws;
};
