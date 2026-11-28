#include "../main.h"
#include "../game/game.h"
#include "../net/netgame.h"
#include "gui.h"
#include "samp_widgets/phonephotos.h"
#include "samp_widgets/celofs.h"
#include "samp_widgets/criarpersonagem.h"
#include "../gui/samp_widgets/hudstate.h"
#include "../playertags.h"
#include "../net/playerbubblepool.h"
#include "vendor/str_obfuscator/str_obfuscator.hpp"
// voice
#include "../voice_new/Plugin.h"
#include "../voice_new/MicroIcon.h"
#include "../voice_new/SpeakerList.h"
#include "../voice_new/Network.h"

#include "../gui/samp_widgets/voicebutton.h"
#include "game/Textures/TextureDatabaseRuntime.h"
#include "game/Streaming.h"
#include "game/Pools.h"

extern CNetGame* pNetGame;
extern CPlayerTags* pPlayerTags;
extern UI* pUI;
bool InventoryIsOpenNow();   // gui/samp_widgets/inventory.cpp

UI::UI(const ImVec2& display_size, const std::string& font_path)
	: Widget(), ImGuiWrapper(display_size, font_path)
{
	UISettings::Initialize(display_size);
	this->setFixedSize(display_size);
}

bool UI::initialize()
{
	if (!ImGuiWrapper::initialize()) return false;

	m_splashScreen = new SplashScreen();
	this->addChild(m_splashScreen);
	m_splashScreen->setFixedSize(size());
	m_splashScreen->setPosition(ImVec2(0.0f, 0.0f));
	m_splashScreen->setVisible(true);

	m_chat = new Chat();
	this->addChild(m_chat);
	m_chat->setFixedSize(UISettings::chatSize());
	m_chat->setPosition(UISettings::chatPos());
	m_chat->setItemSize(UISettings::chatItemSize());
	m_chat->setVisible(false);

	m_buttonPanel = new ButtonPanel();
	this->addChild(m_buttonPanel);
	m_buttonPanel->setFixedSize(UISettings::buttonPanelSize());
	m_buttonPanel->setPosition(UISettings::buttonPanelPos());
	m_buttonPanel->setVisible(false);

	m_voiceButton = new VoiceButton();
	this->addChild(m_voiceButton);
	m_voiceButton->setFixedSize(UISettings::buttonVoiceSize());
	m_voiceButton->setPosition(UISettings::buttonVoicePos());
	m_voiceButton->setVisible(false);

	// Seletor de armas radial: botao no canto inferior direito + roda (cobre a tela; o proprio WeaponBar calcula tudo).
	{
		m_weaponBar = new WeaponBar();
		this->addChild(m_weaponBar);
		m_weaponBar->setFixedSize(WeaponBar::SizeFor(size()));
		m_weaponBar->setPosition(WeaponBar::PosFor(size()));
		m_weaponBar->setVisible(true);   // o proprio draw() so desenha com o jogador em campo
	}

	// Botao P2 (entrar como passageiro) ao lado do botao nativo do carro (P1 = motorista). So aparece perto de um veiculo.
	{
		m_passengerButton = new PassengerButton();
		this->addChild(m_passengerButton);
		m_passengerButton->setFixedSize(PassengerButton::SizeFor(size()));
		m_passengerButton->setPosition(PassengerButton::PosFor(size()));
		m_passengerButton->setVisible(true);   // o proprio draw() decide quando aparece
	}

	// Botao de PULO proprio (icone hud_crouch do texdb/mobile) ao lado do botao nativo de correr; o pulo nativo foi removido (pad.cpp).
	{
		m_jumpButton = new JumpButton();
		this->addChild(m_jumpButton);
		m_jumpButton->setFixedSize(JumpButton::SizeFor(size()));
		m_jumpButton->setPosition(JumpButton::PosFor(size()));
		m_jumpButton->setVisible(true);   // o proprio draw() decide quando aparece
	}

	// Barra de abas Dialogo|Inventario|Perfil|Tarefas|Ajuda, 2 estilos: /tablistmx 1|2|0 (o proprio draw() decide quando aparece)
	{
		m_tabListMX = new TabListMX();
		this->addChild(m_tabListMX);
		m_tabListMX->setFixedSize(TabListMX::SizeFor(size()));
		m_tabListMX->setPosition(TabListMX::PosFor(size()));
		m_tabListMX->setVisible(true);
	}

	// Controles MODERNOS (joystick analogico + botoes). So desenham/atuam com o modo moderno escolhido (ControlMode).
	{
		m_modernControls = new ModernControls();
		this->addChild(m_modernControls);
		m_modernControls->setFixedSize(size());
		m_modernControls->setPosition(ImVec2(0.0f, 0.0f));
		m_modernControls->setVisible(true);
	}

	// Avisos no canto (sucesso/erro/aviso) + velocimetro com botoes de motor e trava; tudo vem do servidor (RPC 247)
	{
		m_vehHud = new VehHudWidget();
		this->addChild(m_vehHud);
		m_vehHud->setFixedSize(VehHudWidget::SizeFor(size()));
		m_vehHud->setPosition(VehHudWidget::PosFor(size()));
		m_vehHud->setVisible(true);      // o proprio draw() decide quando aparece
	}

	// HUD do jogador (logo Maximo RP + vida/colete/fome/energia/sede + dinheiro): canto superior direito.
	{
		m_hud = new HudInfo();
		this->addChild(m_hud);
		m_hud->setFixedSize(HudInfo::SizeFor(size()));
		m_hud->setPosition(HudInfo::PosFor(size()));
		m_hud->setVisible(true);         // o proprio draw() decide quando aparece
	}

	m_spawn = new Spawn();
	this->addChild(m_spawn);
	m_spawn->setFixedSize(UISettings::spawnSize());
	m_spawn->setPosition(UISettings::spawnPos());
	m_spawn->setVisible(false);

	m_dialog = new Dialog();
	this->addChild(m_dialog);
	m_dialog->setVisible(false);
	m_dialog->setMinSize(UISettings::dialogMinSize());
	m_dialog->setMaxSize(UISettings::dialogMaxSize());

	m_keyboard = new Keyboard();
	this->addChild(m_keyboard);
	m_keyboard->setFixedSize(UISettings::keyboardSize());
	m_keyboard->setPosition(UISettings::keyboardPos());
	m_keyboard->setVisible(false);

	m_playerTabList = new PlayerTabList();
	this->addChild(m_playerTabList);
	m_playerTabList->setMinSize(UISettings::dialogMinSize());
	m_playerTabList->setMaxSize(UISettings::dialogMaxSize());
	m_playerTabList->setVisible(false);

	// Inventario Maximo RP (abre por ordem do servidor: /inv). Fica abaixo do menu.
	m_inventory = new InventoryUI();
	this->addChild(m_inventory);
	m_inventory->setFixedSize(size());
	m_inventory->setPosition(ImVec2(0.0f, 0.0f));
	m_inventory->setVisible(true);

	// Central da Cidade (scoreboard): abre por /central (servidor) ou pela aba Perfil. So desenha quando aberta.
	m_central = new CentralUI();
	this->addChild(m_central);
	m_central->setFixedSize(size());
	m_central->setPosition(ImVec2(0.0f, 0.0f));
	m_central->setVisible(true);

	// Mapa aberto (/mapa, aba MAPA do menu ou servidor). So desenha quando aberto.
	m_worldmap = new WorldMapWidget();
	this->addChild(m_worldmap);
	m_worldmap->setFixedSize(size());
	m_worldmap->setPosition(ImVec2(0.0f, 0.0f));
	m_worldmap->setVisible(true);

	// Provador (/provador): personalizacao do /skin7. So desenha quando aberto; os toques sao
	// capturados em AND_TouchEvent_hook (Provador::HandleRawTouch).
	m_provador = new Provador();
	this->addChild(m_provador);
	m_provador->setFixedSize(size());
	m_provador->setPosition(ImVec2(0.0f, 0.0f));
	m_provador->setVisible(true);

	// Agencia de Empregos (aberta pelo servidor: RPC 245). So desenha quando aberta; toques em AND_TouchEvent_hook (JobsUI::HandleRawTouch).
	m_jobs = new JobsUI();
	this->addChild(m_jobs);
	m_jobs->setFixedSize(size());
	m_jobs->setPosition(ImVec2(0.0f, 0.0f));
	m_jobs->setVisible(true);

	// Gerenciador de Grupo (/grupo, aberto pelo servidor: RPC 245 op 16). Toques em AND_TouchEvent_hook (OrgPanelWidget::HandleRawTouch).
	m_orgpanel = new OrgPanelWidget();
	this->addChild(m_orgpanel);
	m_orgpanel->setFixedSize(size());
	m_orgpanel->setPosition(ImVec2(0.0f, 0.0f));
	m_orgpanel->setVisible(true);

	// Menu "Maximo RP" (substitui o menu de pausa nativo). Ultimo filho = desenhado por cima.
	// So desenha quando aberto (/menu ou botao Voltar); a captura de toque fica em AND_TouchEvent_hook.
	m_maximoMenu = new MaximoMenu();
	this->addChild(m_maximoMenu);
	m_maximoMenu->setFixedSize(size());
	m_maximoMenu->setPosition(ImVec2(0.0f, 0.0f));
	m_maximoMenu->setVisible(true);

	// Maximo OS (tablet interno, etapa 1). Desenha so quando aberto (/tablet); captura de toque em AND_TouchEvent_hook.
	m_maximoOS = new MaximoOSWidget();
	this->addChild(m_maximoOS);
	m_maximoOS->setFixedSize(size());
	m_maximoOS->setPosition(ImVec2(0.0f, 0.0f));
	m_maximoOS->setVisible(true);

	// Painel de ajuste do celular na mao (/celofs sem parametros). So desenha quando aberto; toque capturado em AND_TouchEvent_hook.
	m_celofs = new CelOfsPanel();
	this->addChild(m_celofs);
	m_celofs->setFixedSize(size());
	m_celofs->setPosition(ImVec2(0.0f, 0.0f));
	m_celofs->setVisible(true);
	m_maskofs = new MaskOfsPanel();   // painel /mascaraajuste (mascaras na cabeca)
	this->addChild(m_maskofs);
	m_maskofs->setFixedSize(size());
	m_maskofs->setPosition(ImVec2(0.0f, 0.0f));
	m_maskofs->setVisible(true);

	// Celular do Maximo RP (iPhone vertical, /celular). Desenha so quando aberto; captura de toque por regiao em AND_TouchEvent_hook.
	m_phone = new PhoneWidget();
	this->addChild(m_phone);
	m_phone->setFixedSize(size());
	m_phone->setPosition(ImVec2(0.0f, 0.0f));
	m_phone->setVisible(true);

	// Tela de escolha de controles (CLASSICO x MODERNO): so aparece na 1a vez ou pelo menu CONTROLES; captura de toque em AND_TouchEvent_hook.
	m_controlsSelector = new ControlsSelector();
	this->addChild(m_controlsSelector);
	m_controlsSelector->setFixedSize(size());
	m_controlsSelector->setPosition(ImVec2(0.0f, 0.0f));
	m_controlsSelector->setVisible(true);

    label = new Label(" ", ImColor(1.0f, 1.0f, 1.0f), true, UISettings::fontSize() / 2);
    pUI->addChild(label);

    label2 = new Label(" ", ImColor(1.0f, 1.0f, 1.0f), true, UISettings::fontSize() / 2);
    pUI->addChild(label2);

    label3 = new Label(" ", ImColor(1.0f, 1.0f, 1.0f), true, UISettings::fontSize() / 2);
    pUI->addChild(label3);

    label4 = new Label(" ", ImColor(1.0f, 1.0f, 1.0f), true, UISettings::fontSize() / 2);
    pUI->addChild(label4);

    // ==== version ==== //
    //d_label = new Label("", ImColor(1.0f, 1.0f, 1.0f), true, UISettings::fontSize() / 2);
    //this->addChild(d_label);
   // d_label->setPosition(ImVec2(3.0, 55.0));

	return true;
}

void UI::render()
{
	PhonePhotos::FrameHook();      // foto do celular: le a tela do jogo ANTES de qualquer widget (celular/HUD) ser desenhado
	ImGuiWrapper::render();

    renderDebug();

    ProcessPushedTextdraws();

	if (m_bNeedClearMousePos) {
		ImGuiIO& io = ImGui::GetIO();
		io.MousePos = ImVec2(-1, -1);
		m_bNeedClearMousePos = false;
	}
}

void UI::shutdown()
{
	ImGuiWrapper::shutdown();
}

void UI::drawList()
{
	if (!visible()) return;

	// Intro cinema (barras pretas + logo): desenhada POR CIMA de tudo, em qualquer caminho de saida desta funcao
	struct CinemaGuard { ImGuiRenderer* r; ~CinemaGuard() { HudDrawCinemaIntro(r); } } cinemaGuard{ renderer() };

	/*Label* label;
	label = new Label("1.0.11", ImColor(1.0f, 1.0f, 1.0f), true, UISettings::fontSize() / 2);
	label->setPosition(ImVec2(0.0, 0.0));
	this->addChild(label);*/

	if (Hud::g.hideAll.load())
	{
		// jogador congelado (cutscene): nenhuma HUD; so dialogos/teclado continuam (senao o jogador ficaria preso)
		if ((JobsUI::IsOpen() || CharCreate::Active()) && m_jobs) m_jobs->draw(renderer());      // agencia aberta pelo servidor: desenha mesmo com o jogador congelado
		if (OrgPanelWidget::IsOpen() && m_orgpanel) m_orgpanel->draw(renderer());
		if (VehHud::InTrunk() && m_vehHud) m_vehHud->draw(renderer());      // dentro do porta-malas o servidor congela o jogador: o botao "Sair" e os avisos continuam
		if (m_dialog && m_dialog->visible()) m_dialog->draw(renderer());
		if (m_keyboard && m_keyboard->visible()) m_keyboard->draw(renderer());
		return;
	}

	if (OrgPanelWidget::IsOpen() && m_orgpanel)
	{
		// Gerenciador de Grupo aberto: tela cheia, esconde TODO o HUD; so o painel + dialogo/teclado do jogo
		m_orgpanel->draw(renderer());
		if (m_dialog && m_dialog->visible()) m_dialog->draw(renderer());
		if (m_keyboard && m_keyboard->visible()) m_keyboard->draw(renderer());
		return;
	}

	if (GarageIsOpenNow() && m_jobs)
	{
		// garagem aberta: esconde TODO o HUD (radar, chat, etiquetas, botoes); so a garagem + dialogo/teclado
		m_jobs->draw(renderer());
		if (m_dialog && m_dialog->visible()) m_dialog->draw(renderer());
		if (m_keyboard && m_keyboard->visible()) m_keyboard->draw(renderer());
		return;
	}

	if (InventoryIsOpenNow() && m_inventory)
	{
		// inventario aberto: esconde TODO o HUD (radar/icones/slots do HUD/chat/etiquetas); so o inventario + dialogo/teclado
		m_inventory->draw(renderer());
		if (m_dialog && m_dialog->visible()) m_dialog->draw(renderer());
		if (m_keyboard && m_keyboard->visible()) m_keyboard->draw(renderer());
		return;
	}

	if (pPlayerTags) pPlayerTags->Render(renderer());
	if (pNetGame && pNetGame->GetTextLabelPool()) pNetGame->GetTextLabelPool()->Render(renderer());
	if (pNetGame && pNetGame->GetPlayerBubblePool()) pNetGame->GetPlayerBubblePool()->Render(renderer());

	draw(renderer());
}

void UI::touchEvent(const ImVec2& pos, TouchType type)
{
	/* 
		� ������� ����������
		1 - ����������
		2 - ������
		3 - ���
	*/

	if (m_keyboard->visible() && m_keyboard->contains(pos))
	{
		m_keyboard->touchEvent(pos, type);
		return;
	}

	if (m_dialog->visible() && m_dialog->contains(pos))
	{
		m_dialog->touchEvent(pos, type);
		return;
	}

	Widget::touchEvent(pos, type);
}

enum eTouchType
{
	TOUCH_POP = 1,
	TOUCH_PUSH = 2,
	TOUCH_MOVE = 3
};

bool UI::OnTouchEvent(int type, bool multi, int x, int y)
{
	ImGuiIO& io = ImGui::GetIO();

	/*
	switch (type)
	{
	case 1://TOUCH_PUSH:
		io.MousePos = ImVec2(x, y);
		io.MouseDown[0] = true;
		MyLog2("TOUCH_PUSH");
		break;

	case 2://TOUCH_POP:
		io.MouseDown[0] = false;
		m_bNeedClearMousePos = true;
		MyLog2("TOUCH_POP");
		break;

	case 3://TOUCH_MOVE:
		io.MousePos = ImVec2(x, y);
		MyLog2("TOUCH_MOVE");
		break;
	}*/
	VoiceButton* vbutton = pUI->voicebutton();
	switch (type)
	{
	case TOUCH_PUSH:
		io.MousePos = ImVec2(x, y);
		io.MouseDown[0] = true;
		break;

	case TOUCH_POP:
		io.MouseDown[0] = false;
		m_bNeedClearMousePos = true;
		break;

	case TOUCH_MOVE:
		io.MousePos = ImVec2(x, y);
		//if (vbutton->countdown > 50) vbutton->countdown = 20;
		break;
	}

	return true;
}

#include "../settings.h"
extern CGame *pGame;
extern CSettings* pSettings;
void UI::renderDebug()
{
    if(!pSettings->Get().iFPSCounter) return;

    char szStr[30];
    char szStrMem[64];
    char szStrPos[64];

    ImVec2 pos = ImVec2(pUI->ScaleX(40.0f), pUI->ScaleY(540.0f));

    static float fps = 120.f;
        static auto lastTick = CTimer::m_snTimeInMillisecondsNonClipped;
        if(CTimer::m_snTimeInMillisecondsNonClipped - lastTick > 500) {
            lastTick = CTimer::m_snTimeInMillisecondsNonClipped;
            fps = std::clamp(CTimer::game_FPS, 10.f, (float) 120);
        }
        snprintf(&szStr[0], sizeof(szStr), "FPS: %.0f", fps);

        label->setText(&szStr[0]);
        label->setPosition(pos);

        /*auto &msUsed = CStreaming::ms_memoryUsed;
        auto &msAvailable = CStreaming::ms_memoryAvailable;

        struct mallinfo memInfo = mallinfo();
        int totalAllocatedMB  = memInfo.uordblks / (1024 * 1024);

        snprintf(&szStrMem[0], sizeof(szStrMem), "MEM: %d mb (stream %d/%d) (Tex %d MB)",
                 totalAllocatedMB,
                 msUsed / (1024 * 1024),
                 msAvailable / (1024 * 1024),
                 TextureDatabaseRuntime::storedTexels / (1024 * 1024)
        );

        pos = ImVec2(pUI->ScaleX(40.0f), pUI->ScaleY(1080.0f - UISettings::fontSize() * 9));

        label2->setText(&szStrMem[0]);
        label2->setPosition(pos);

        if (pGame->FindPlayerPed()->m_pPed)
        {
            snprintf(&szStrPos[0], sizeof(szStrPos), "POS: %.2f, %.2f, %.2f", pGame->FindPlayerPed()->m_pPed->m_matrix->m_pos.x, pGame->FindPlayerPed()->m_pPed->m_matrix->m_pos.y, pGame->FindPlayerPed()->m_pPed->m_matrix->m_pos.z);
            pos = ImVec2(pUI->ScaleX(40.0f), pUI->ScaleY(1080.0f - UISettings::fontSize() * 8));
            label3->setText(&szStrPos[0]);
            label3->setPosition(pos);
        }
        //Log("pools = %d mem = %d", GetPedPoolGta()->GetNoOfUsedSpaces(), totalAllocatedMB);
        char debugPools[250];
        snprintf(&debugPools[0], sizeof(debugPools), "NSingle: %d; NDouble: %d; Peds: %d; Veh's: %d; Obj: %d; EntryInf: %d; Dummies: %d, Buildings: %d",
                 GetPtrNodeSingleLinkPool()->GetNoOfUsedSpaces(),
                 GetPtrNodeDoubleLinkPool()->GetNoOfUsedSpaces(),
                 GetPedPoolGta()->GetNoOfUsedSpaces(),
                 GetVehiclePoolGta()->GetNoOfUsedSpaces(),
                 GetObjectPoolGta()->GetNoOfUsedSpaces(),
                 GetEntryInfoNodePool()->GetNoOfUsedSpaces(),
                 GetDummyPool()->GetNoOfUsedSpaces(),
                 GetBuildingPool()->GetNoOfUsedSpaces()
                 );

        pos = ImVec2(pUI->ScaleX(40.0f), pUI->ScaleY(1080.0f - UISettings::fontSize() * 1));

        label4->setText(&debugPools[0]);
        label4->setPosition(pos);*/
}

void UI::PushToBufferedQueueTextDrawPressed(uint16_t textdrawId)
{
    BUFFERED_COMMAND_TEXTDRAW* pCmd = m_BufferedCommandTextdraws.WriteLock();

    pCmd->textdrawId = textdrawId;

    m_BufferedCommandTextdraws.WriteUnlock();
}

void UI::ProcessPushedTextdraws()
{
    BUFFERED_COMMAND_TEXTDRAW* pCmd = nullptr;
    while (pCmd = m_BufferedCommandTextdraws.ReadLock())
    {
        RakNet::BitStream bs;
        bs.Write(pCmd->textdrawId);
        pNetGame->GetRakClient()->RPC(&RPC_ClickTextDraw, &bs, HIGH_PRIORITY, RELIABLE_SEQUENCED, 0, false, UNASSIGNED_NETWORK_ID, 0);
        m_BufferedCommandTextdraws.ReadUnlock();
    }
}
