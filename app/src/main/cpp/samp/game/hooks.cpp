#include "sleek.h"
#include "CarryTuner.h"
#include "TargetMenu.h"
#include "CarPlate.h"
#include "CarBau.h"
#include <cmath>
#include <algorithm>
#include "Diag.h"
#include <GLES2/gl2.h>
#include <cstring>
#include <atomic>
#include <dlfcn.h>
#include <mutex>
#include "RadarSkin.h"
#include "../main.h"
#include "../vendor/armhook/patch.h"
#include "game.h"
#include "DamageRules.h"
#include "camerazoom.h"
#include "camguard.h"
#include "../net/netgame.h"
#include "../gui/gui.h"
#include "../gui/samp_widgets/hudstate.h"
#include "../gui/samp_widgets/minimaptap_logic.h"
#include "../gui/samp_widgets/worldmap.h"
#include "../gui/samp_widgets/MiniRoute.h"
#include "../gui/samp_widgets/MiniCity.h"
#include "RW/RenderWare.h"
#include "RW/RwHelper.h"
#include <chrono>
#include "Textures/TextureDatabase.h"
#include "Textures/TextureDatabaseEntry.h"
#include "Textures/TextureDatabaseRuntime.h"
#include "Scene.h"
#include "sprite2d.h"
#include "Entity/PlayerPedGta.h"
#include "Pools.h"
#include "java/jniutil.h"
#include "game/Models/ModelInfo.h"
#include "MatrixLink.h"
#include "MatrixLinkList.h"
#include "game/Collision/Collision.h"
#include "TxdStore.h"
#include "util/CUtil.h"
#include "Coronas.h"
#include "multitouch.h"
#include "Streaming.h"
#include "References.h"
#include "VisibilityPlugins.h"
#include "Hose.h"
#include "ScooterRider.h"
#include "IdCard3D.h"
#include "Flag.h"
#include "MapTeleport.h"
#include "Giroflex.h"
#include "Weapskin.h"
#include "game/Animation/AnimManager.h"
#include "FileLoader.h"
#include "Renderer.h"
#include "CrossHair.h"
#include "World.h"
#include "playerped.h"
#include "Entity/CPedGTA.h"
#include "PlayerPedData.h"
#include "PedClothesDesc.h"
#include "ClothesTest.h"
#include "ClothesSync.h"
#include "CustomSkin.h"
#include "Plugins/RpAnimBlendPlugin/RpAnimBlend.h"
#include "CustomSkinStream.h"
#include "CorpTex.h"
//#include "CPedGTA.h"
extern UI* pUI;
extern CGame* pGame;
extern CNetGame *pNetGame;
bool InventoryIsOpenNow();   // gui/samp_widgets/inventory.cpp
#include "../gui/samp_widgets/orgpanel.h"
extern MaterialTextGenerator* pMaterialTextGenerator;

// Clothing changes are queued by /testeclothes and applied only after the
// original CGame::Process call returns. The descriptor mutation and native
// RebuildPlayer call therefore run together on the game-processing thread.
struct PendingPlayerClothesRequest
{
    CPlayerPedGta* player = nullptr;
    bool applyClothesChange = false;
    const char* texture = nullptr; // test uses string literals with static lifetime
    const char* model = nullptr;
    int component = -1;
};

static std::mutex g_PendingClothesMutex;
static PendingPlayerClothesRequest g_PendingClothesRequest{};
static std::atomic<bool> g_ClothesBuildDebugActive{false};
static void ProcessPendingPlayerClothesRebuild();

uint8_t byteInternalPlayer = 0;
CPedGTA* dwCurPlayerActor = 0;
uint8_t byteCurPlayer = 0;

extern "C" uintptr_t get_lib()
{
	return g_libGTASA;
}
// 0.3.7
PLAYERID FindPlayerIDFromGtaPtr(CEntityGTA* pEntity)
{
	if (pEntity == nullptr) return INVALID_PLAYER_ID;

	CPlayerPool* pPlayerPool = pNetGame->GetPlayerPool();
	CVehiclePool* pVehiclePool = pNetGame->GetVehiclePool();

	PLAYERID PlayerID = pPlayerPool->FindRemotePlayerIDFromGtaPtr((CPedGTA*)pEntity);
	if (PlayerID != INVALID_PLAYER_ID) return PlayerID;

	VEHICLEID VehicleID = pVehiclePool->FindIDFromGtaPtr((CVehicleGTA*)pEntity);
	if (VehicleID != INVALID_VEHICLE_ID)
	{
		for (PLAYERID i = 0; i < MAX_PLAYERS; i++)
		{
			CRemotePlayer* pRemotePlayer = pPlayerPool->GetAt(i);
			if (pRemotePlayer && pRemotePlayer->CurrentVehicleID() == VehicleID) {
				return i;
			}
		}
	}

	return INVALID_PLAYER_ID;
}
// 0.3.7
PLAYERID FindActorIDFromGtaPtr(CPedGTA* pPed)
{
	if (pPed) {
		return pNetGame->GetActorPool()->FindIDFromGtaPtr(pPed);
	}

	return INVALID_PLAYER_ID;
}
/* RADAR REAL POSITION - START
 *
 * The radar screen rectangle is reached through:
 *
 *   g_libGTASA + 0x850910 -> radar/UI state pointer
 *   state + 0x508          -> screen rect pointer
 *   rect + 0x2C            -> LEFT
 *   rect + 0x30            -> TOP
 *   rect + 0x34            -> RIGHT
 *   rect + 0x38            -> BOTTOM
 *
 * The normal radar transform also uses:
 *
 *   g_libGTASA + 0x8519B0 -> radar transform state
 *   +0x8C                  -> transform mode flag
 *   +0x78                  -> scale
 *   +0x7C                  -> X screen offset
 *   +0x80                  -> 2 * Y screen offset
 *
 * We temporarily move both coordinate systems while CHud::DrawRadar()
 * is executing, then restore the original values immediately.
 *
 * This keeps the GTA radar world/map logic intact while moving:
 *   - radar map
 *   - radar background
 *   - blips
 *   - player/"you are here" marker
 *   - radar mask/transform-based elements
 *
 * TEST POSITION:
 *   X = +300.0f
 *   Y =   +0.0f
 *
 * Change only g_RadarOffsetX/Y to choose another position.
 */

/* RADAR MOVE CONFIG */
static float g_RadarOffsetX = 0.0f;//antigo 300.0f
static float g_RadarOffsetY = 0.0f;

struct RadarScreenRect
{
    float left;
    float top;
    float right;
    float bottom;
};

static RadarScreenRect* GetRadarScreenRect()
{
    if (!g_libGTASA)
        return nullptr;

    /*
     * Disassembly:
     *
     *   adrp x8, 0x850000
     *   ldr  x8, [x8, #0x910]
     *   ldr  x21,[x8, #0x508]
     *
     * So:
     *   *(uintptr_t*)(base + 0x850910) -> radar state
     *   *(uintptr_t*)(radar state + 0x508) -> screen rect
     */
    uintptr_t radarState =
        *reinterpret_cast<uintptr_t*>(
            g_libGTASA + 0x850910
        );

    if (!radarState)
        return nullptr;

    uintptr_t rectAddress =
        *reinterpret_cast<uintptr_t*>(
            radarState + 0x508
        );

    if (!rectAddress)
        return nullptr;

    return reinterpret_cast<RadarScreenRect*>(
        rectAddress + 0x2C
    );
}

static uintptr_t GetRadarTransformState()
{
    if (!g_libGTASA)
        return 0;

    /*
     * TransformRadarPointToScreenSpace and DrawRadarMask use:
     *
     *   adrp x8, 0x851000
     *   ldr  x8, [x8, #0x9B0]
     */
    return *reinterpret_cast<uintptr_t*>(
        g_libGTASA + 0x8519B0
    );
}

/*
 * Move the radar coordinate systems before the original
 * CHud::DrawRadar() starts.
 */
static void BeginRadarMove(
    RadarScreenRect*& rect,
    uintptr_t& transformState,
    float& oldLeft,
    float& oldTop,
    float& oldRight,
    float& oldBottom,
    bool& rectChanged,
    float& oldTransformX,
    float& oldTransformY,
    bool& transformChanged
)
{
    rect = GetRadarScreenRect();

    transformState = GetRadarTransformState();

    rectChanged = false;
    transformChanged = false;

    if (rect)
    {
        oldLeft   = rect->left;
        oldTop    = rect->top;
        oldRight  = rect->right;
        oldBottom = rect->bottom;

	const float radarScale = 0.70f;//tamanho scale 2

	float centerX = (oldLeft + oldRight) * 0.5f;
	float centerY = (oldTop + oldBottom) * 0.5f;

	float halfWidth  = (oldRight - oldLeft) * 0.5f;
	float halfHeight = (oldBottom - oldTop) * 0.5f;

	halfWidth  *= radarScale;
	halfHeight *= radarScale;

	rect->left   = centerX - halfWidth + g_RadarOffsetX;
	rect->right  = centerX + halfWidth + g_RadarOffsetX;
	rect->top    = centerY - halfHeight + g_RadarOffsetY;
	rect->bottom = centerY + halfHeight + g_RadarOffsetY;

	rectChanged = true;

    }

    /*
     * Normal TransformRadarPointToScreenSpace() path:
     *
     *   OUT.X = IN.X * state[0x78] + state[0x7C]
     *
     *   OUT.Y = state[0x80] * 0.5
     *            - IN.Y * state[0x78]
     *
     * Therefore a screen movement of:
     *
     *   +X -> +g_RadarOffsetX in 0x7C
     *   +Y -> +2*g_RadarOffsetY in 0x80
     *
     * is required.
     *
     * We only modify these when the transform mode flag (+0x8C)
     * is enabled. In the other mode the screen rect above is used.
     */
    if (transformState)
    {
        uint8_t transformMode =
            *reinterpret_cast<uint8_t*>(
                transformState + 0x8C
            );

        if (transformMode)
        {
            float* transformX =
                reinterpret_cast<float*>(
                    transformState + 0x7C
                );

            float* transformY =
                reinterpret_cast<float*>(
                    transformState + 0x80
                );

            oldTransformX = *transformX;
            oldTransformY = *transformY;

            *transformX += g_RadarOffsetX;
            *transformY += g_RadarOffsetY * 2.0f;

            transformChanged = true;
        }
    }
}

static void EndRadarMove(
    RadarScreenRect* rect,
    uintptr_t transformState,
    float oldLeft,
    float oldTop,
    float oldRight,
    float oldBottom,
    bool rectChanged,
    float oldTransformX,
    float oldTransformY,
    bool transformChanged
)
{
    if (transformChanged && transformState)
    {
        *reinterpret_cast<float*>(
            transformState + 0x7C
        ) = oldTransformX;

        *reinterpret_cast<float*>(
            transformState + 0x80
        ) = oldTransformY;
    }

    if (rectChanged && rect)
    {
        rect->left   = oldLeft;
        rect->top    = oldTop;
        rect->right  = oldRight;
        rect->bottom = oldBottom;
    }
}

/*void (*CHud__Initialise)() = nullptr;

void CHud__Initialise_hook()
{
    if (pUI && pUI->chat())
        pUI->chat()->addDebugMessage(
            "[RADAR INIT] CHud::Initialise ENTROU"
        );

       FLog("[CHUD INITIALISE] >>> ENTROU");

    if (CHud__Initialise)
        CHud__Initialise();

    if (pUI && pUI->chat())
        pUI->chat()->addDebugMessage(
            "[RADAR INIT] CHud::Initialise TERMINOU"
        );
       FLog("[CHUD INITIALISE] <<< SAIU");
}*/

// ============================================================
// RADAR MASK - alteração segura dos 8 vértices
// ============================================================

static bool g_InRadarMask = false;
static int g_RadarMaskDebugCount = 0;

void (*CRadar__DrawRadarMask)(void);

void (*CSprite2d__SetMaskVertices)(
    int count,
    float* vertices
);

void CRadar__DrawRadarMask_hook()
{
    static int debugCount = 0;

    if (pUI && pUI->chat() && debugCount < 3)
    {
      /*  pUI->chat()->addDebugMessage(
            "[RADAR MASK] DrawRadarMask #%d",
            debugCount + 1
        );*/
        debugCount++;
    }

    bool previous = g_InRadarMask;
    g_InRadarMask = true;

    CRadar__DrawRadarMask();

    g_InRadarMask = previous;
}

void CSprite2d__SetMaskVertices_hook(
    int count,
    float* vertices
)
{
    if (g_InRadarMask && count == 8 && vertices)
    {
        float centerX = 0.0f;
        float centerY = 0.0f;

        // Centro dos 8 vértices
        for (int i = 0; i < 8; i++)
        {
            centerX += vertices[i * 2];
            centerY += vertices[i * 2 + 1];
        }

        centerX /= 8.0f;
        centerY /= 8.0f;

        // Raio horizontal/vertical original
        float radiusX = 0.0f;
        float radiusY = 0.0f;

        for (int i = 0; i < 8; i++)
        {
            float dx = fabsf(vertices[i * 2] - centerX);
            float dy = fabsf(vertices[i * 2 + 1] - centerY);

            if (dx > radiusX)
                radiusX = dx;

            if (dy > radiusY)
                radiusY = dy;
        }

        if (radiusX > 1.0f && radiusY > 1.0f)
        {
            // 2.0 = círculo/ellipse original
            // 3.0 = levemente quadrado
            // 4.0 = quadrado arredondado
            // 6.0 = mais quadrado
            const float exponent = 6.0f;//antigo 4.0f
            const float invExponent = 1.0f / exponent;//antigo 1.0f
           const float radarScale = 1.10f;//off tamanho scale off nao pega
            for (int i = 0; i < 8; i++)
            {
                float dx = vertices[i * 2] - centerX;
                float dy = vertices[i * 2 + 1] - centerY;

                float x = dx / radiusX;
                float y = dy / radiusY;

                float ax = fabsf(x);
                float ay = fabsf(y);

                float denominator =
                    powf(
                        powf(ax, exponent) +
                        powf(ay, exponent),
                        invExponent
                    );

                if (denominator > 0.0001f)
                {
                    x /= denominator;
                    y /= denominator;
                }
vertices[i * 2] =
    centerX + (x * radiusX * radarScale);

vertices[i * 2 + 1] =
    centerY + (y * radiusY * radarScale);

            }
        }
    }

    if (g_InRadarMask && count == 8 && vertices)
        MiniRoute::SetMask(vertices, 8);   // formato REAL do minimapa (para recortar a rota da seta/GPS)

    CSprite2d__SetMaskVertices(
        count,
        vertices
    );
}

void (*CHud__DrawRadar)(void);

// ============================================================
// ROTA NO MINIMAPA (GPS): converte a rota (coordenadas do mundo, publicada por WorldMapUI.h) para PIXELS usando as
// funcoes do PROPRIO jogo e guarda as polilinhas ja recortadas no disco do radar. Roda logo depois de CHud::DrawRadar(),
// ainda com o retangulo/transformacao do radar deslocados/escalados pelo projeto (BeginRadarMove), por isso o resultado
// bate com o radar que aparece na tela. O desenho em si e feito pelo ImGui (Ui::DrawMiniRoute).
// Enderecos por SIMBOLO exportado do libGTASA (nada de offset fixo); se faltar algum, a rota no minimapa simplesmente nao aparece.
// ============================================================
struct MiniV2 { float x, y; };
typedef void (*MiniXformFn)(MiniV2* out, const MiniV2* in);

static void MiniRoute_AfterRadar()
{
    const bool routeOn = MiniRoute::gEnabled.load();   // a linha da rota pode estar desligada (/mapa minimapa off) e a cidade continuar
    if (!routeOn) MiniRoute::ClearScreen();
    static bool resolved = false;
    static MiniXformFn toRadar = nullptr, toScreen = nullptr;
    if (!resolved)
    {
        resolved = true;
        if (CHook::lib)
        {
            toRadar  = (MiniXformFn)dlsym(CHook::lib, "_ZN6CRadar35TransformRealWorldPointToRadarSpaceER9CVector2DRKS0_");
            toScreen = (MiniXformFn)dlsym(CHook::lib, "_ZN6CRadar32TransformRadarPointToScreenSpaceER9CVector2DRKS0_");
        }
        FLog("[MINIMAPA] rota: TransformRealWorldPointToRadarSpace=%p TransformRadarPointToScreenSpace=%p", (void*)toRadar, (void*)toScreen);
    }
    if (!toRadar || !toScreen) { MiniCity::ClearXf(); return; }

    auto fRadar  = [&](MiniRoute::Vec2 w) { MiniV2 in{ w.x, w.y }, out{ 0, 0 }; toRadar(&out, &in); return MiniRoute::Vec2{ out.x, out.y }; };
    auto fScreen = [&](MiniRoute::Vec2 r) { MiniV2 in{ r.x, r.y }, out{ 0, 0 }; toScreen(&out, &in); return MiniRoute::Vec2{ out.x, out.y }; };

    // disco do radar em pixels: centro = (0,0) do espaco do radar; raio = distancia ate (1,0)
    const MiniRoute::Vec2 c = fScreen({ 0.0f, 0.0f }), e = fScreen({ 1.0f, 0.0f });
    const float radiusPx = std::sqrt((e.x - c.x) * (e.x - c.x) + (e.y - c.y) * (e.y - c.y));
    const bool radiusOk = std::isfinite(radiusPx) && radiusPx >= 8.0f && radiusPx <= 2000.0f;
    // recorte no formato real da mascara (quadrado arredondado); sem mascara valida, no disco (raio 0,965 do radar)
    const std::vector<MiniRoute::Vec2> poly = radiusOk ? MiniRoute::MaskPolygon(MiniRoute::GetMask(), c.x, c.y, radiusPx, 0.97f) : std::vector<MiniRoute::Vec2>();

    // ---- CIDADE NOVA no minimapa: mede como o mundo vira pixels no radar (transformacao afim) e publica para a interface desenhar a imagem ----
    MiniCity::ClearXf();
    if (radiusOk && MiniCity::gEnabled.load() && MiniCity::gInCity.load() && pNetGame && pNetGame->GetPlayerPool())
    {
        CLocalPlayer* lp = pNetGame->GetPlayerPool()->GetLocalPlayer();
        CPlayerPed* pp = lp ? lp->GetPlayerPed() : nullptr;
        if (pp && pp->m_pPed)
        {
            const CVector pv = pp->m_pPed->GetPosition();
            const float d = 100.0f;
            const MiniRoute::Vec2 s0 = fScreen(fRadar({ pv.x, pv.y })), sx = fScreen(fRadar({ pv.x + d, pv.y })), sy = fScreen(fRadar({ pv.x, pv.y + d }));
            MiniCity::Xf xf = MiniCity::Make(pv.x, pv.y, s0, sx, sy, d);
            const float ok = xf.ax + xf.ay + xf.bx + xf.by + xf.sx + xf.sy;
            if (std::isfinite(ok) && MiniCity::WorldPerPx(xf) > 0.0f)
            {
                xf.cx = c.x; xf.cy = c.y; xf.rad = radiusPx;
                // A moldura do minimapa deste projeto e um QUADRADO centrado no radar (medido no print: meia-largura ~0,968 do raio). A imagem preenche o quadrado todo.
                {
                    const float hw = radiusPx * MiniCity::gFrame.load();
                    xf.poly = { { c.x - hw, c.y - hw }, { c.x - hw, c.y + hw }, { c.x + hw, c.y + hw }, { c.x + hw, c.y - hw } };
                    if (MiniCity::Side(xf.poly[0], xf.poly[1], { c.x, c.y }) < 0.0f) std::reverse(xf.poly.begin(), xf.poly.end());      // mesmo sentido que o recorte espera
                }
                // rumo do veiculo (motorista) ou do jogador a pe: GetHeading = atan2(-frente.x, frente.y) -> frente = (-sin h, cos h) no mundo
                const float h = pp->m_pPed->pVehicle ? pp->m_pPed->pVehicle->GetHeading() : pp->m_pPed->m_fCurrentRotation;
                const float fx = -std::sin(h) * d, fy = std::cos(h) * d;
                const MiniRoute::Vec2 sf = fScreen(fRadar({ pv.x + fx, pv.y + fy }));
                const float hl = std::hypot(sf.x - s0.x, sf.y - s0.y);
                if (std::isfinite(hl) && hl > 0.001f) { xf.hdx = (sf.x - s0.x) / hl; xf.hdy = (sf.y - s0.y) / hl; }
                using namespace std::chrono;
                MiniCity::PublishXf(std::move(xf), duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
            }
        }
    }

    // ---- rodovia de saida da cidade nova: sempre no minimapa (continuacao San Fierro <-> Cidade Nova) ----
    if (radiusOk && MiniCity::gEnabled.load())
    {
        std::vector<std::vector<MiniRoute::Vec2>> lruns;
        if (!poly.empty()) MiniRoute::BuildPoly(MiniRoute::LinkWorld(), fRadar, fScreen, poly, lruns);
        else MiniRoute::Build(MiniRoute::LinkWorld(), fRadar, fScreen, MiniRoute::kClipRadius, lruns);
        using namespace std::chrono;
        MiniRoute::PublishLink(std::move(lruns), radiusPx, duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    }
    else MiniRoute::ClearLink();

    std::vector<MiniRoute::Vec2> world;
    bool straight = false;
    if (!routeOn || !radiusOk || !MiniRoute::GetWorld(world, straight)) { MiniRoute::ClearScreen(); return; }

    std::vector<std::vector<MiniRoute::Vec2>> runs;
    static int s_logged = 0;
    if (s_logged < 3) { s_logged++; FLog("[MINIMAPA] centro=(%.1f,%.1f) raio=%.1f px, recorte=%s", c.x, c.y, radiusPx, poly.empty() ? "circulo" : "mascara"); }
    if (!poly.empty()) MiniRoute::BuildPoly(world, fRadar, fScreen, poly, runs);
    else MiniRoute::Build(world, fRadar, fScreen, MiniRoute::kClipRadius, runs);
    using namespace std::chrono;
    MiniRoute::PublishScreen(std::move(runs), c.x, c.y, radiusPx, duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void CHud__DrawRadar_hook()
{
    // minimapa so para o MOTORISTA dentro de um veiculo (Hud::g.mapOnlyDriving): fora disso o radar nem e desenhado
    // (o retangulo do minimapa para de ser publicado: o toque que abre o /mapa e o nome do local tambem somem)
    if (!Hud::MapAllowed() || MiniCity::gMapOpen.load()) { MiniRoute::ClearScreen(); MiniRoute::ClearLink(); MiniCity::ClearXf(); return; }      // mapa grande aberto: sem minimapa

    RadarScreenRect* radarRect = nullptr;
    uintptr_t transformState = 0;

    float oldLeft = 0.0f;
    float oldTop = 0.0f;
    float oldRight = 0.0f;
    float oldBottom = 0.0f;

    bool rectChanged = false;

    float oldTransformX = 0.0f;
    float oldTransformY = 0.0f;

    bool transformChanged = false;

    BeginRadarMove(
        radarRect,
        transformState,
        oldLeft,
        oldTop,
        oldRight,
        oldBottom,
        rectChanged,
        oldTransformX,
        oldTransformY,
        transformChanged
    );

    CHud__DrawRadar();

    MiniRoute_AfterRadar();   // rota do GPS no minimapa (ver acima)

    /*
     * Restore the original GTA values immediately after
     * the complete radar rendering pass.
     */
    EndRadarMove(
        radarRect,
        transformState,
        oldLeft,
        oldTop,
        oldRight,
        oldBottom,
        rectChanged,
        oldTransformX,
        oldTransformY,
        transformChanged
    );
}

/* RADAR REAL POSITION - END */

/* =============================================================================== */

void RenderEffects() {
//	RenderEffects();
    CHook::CallFunction<void>(g_libGTASA + 0x6C1D6C);
    CHook::CallFunction<void>(g_libGTASA + 0x6E2FB4);
//    CRopes::Render();   // desligado no projeto: o CRope nativo nao e usado (ver HOSE_MAXIMO.md)
    Hose_Update();        // mangueira (visual, sem colisao): logica + pontos
    Hose_Render();        // mangueira: desenho do tubo (RwIm3D)
    IdCard3D_Render();    // cartao de identidade 3D acima da cabeca (RwIm3D, billboard)
    Flag_Update();        // bandeira 3D com fisica de tecido: simulacao (so as proximas/ativas)
    Flag_Render();        // bandeira 3D: mastro + base + tecido (RwIm3D, com profundidade)
    MapTeleport_Update(); // teleporte de admin pelo mapa: segura o ped, acha o chao, posiciona (so quando ha pedido do servidor)
    ScooterRider::Update(); // piloto do patinete: animacao do recurso MTA (SAMP/anims/scooter.ifp)
    JobsUI_RenderWorld(); // agencia/emprego: anel no chao + icone flutuante na cena 3D (RwIm3D, com profundidade)
//    CGlass::Render();
    CHook::CallFunction<void>(g_libGTASA + 0x6CA5D0);
    CVisibilityPlugins::RenderReallyDrawLastObjects();
    Weapskin_Process();   // skin de arma: reaplica o modelo na mao quando o servidor muda
    CarBau::Tick();       // baus da moto 1194 (lista do servidor)
    Giroflex_Render();    // giroflex: registra as coronas animadas dos veiculos com sirene ligada (antes do desenho)
    CCoronas::Render();

    // FIXME
    CCamera& TheCamera = *reinterpret_cast<CCamera*>(g_libGTASA + 0xBBA8D0);
    auto g_fx = *(uintptr_t *) (g_libGTASA + 0xA062A8);
    CHook::CallFunction<void>(g_libGTASA + 0x433F54, &g_fx, TheCamera.m_pRwCamera, false);

    CHook::CallFunction<void>(g_libGTASA + 0x6F054C);
    CHook::CallFunction<void>(g_libGTASA + 0x6C0268);
    CHook::CallFunction<void>(g_libGTASA + 0x6C552C);
    //   CClouds::VolumetricCloudsRender();
////    if (CHeli::NumberOfSearchLights || CTheScripts::NumberOfScriptSearchLights) {
////        CHeli::Pre_SearchLightCone();
////        CHeli::RenderAllHeliSearchLights();
////        CTheScripts::RenderAllSearchLights();
////        CHeli::Post_SearchLightCone();
////    }
    CHook::CallFunction<void>(g_libGTASA + 0x708DF0);
////    if (CReplay::Mode != MODE_PLAYBACK && !CPad::GetPad(0)->DisablePlayerControls) {
////        FindPlayerPed()->DrawTriangleForMouseRecruitPed();
////    }
    CHook::CallFunction<void>(g_libGTASA + 0x6E50CC);
//    //CVehicleRecording::Render();
    CHook::CallFunction<void>(g_libGTASA + 0x6D6068);
//    //CRenderer::RenderFirstPersonVehicle();
    CHook::CallFunction<void>(g_libGTASA + 0x6DA2B8);

    //DebugModules::Render3D();
}

/*void MainLoop();
void(*Render2dStuff)();
void Render2dStuff_hook()
{
    Render2dStuff();
    if(pNetGame)
    {
        CTextDrawPool* pTextDrawPool = pNetGame->GetTextDrawPool();
        if(pTextDrawPool) pTextDrawPool->Draw();
    }
    if (pUI) pUI->render();
    return;
}*/
void Render2dStuff()
{
    if( CHook::CallFunction<bool>(g_libGTASA + 0x24EA90) ) // emu_IsAltRenderTarget()
        CHook::CallFunction<void>(g_libGTASA + 0x24F5B8); // emu_FlushAltRenderTarget()

    RwRenderStateSet(rwRENDERSTATEZTESTENABLE, RWRSTATE(FALSE));
    RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, RWRSTATE(FALSE));
    RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, RWRSTATE(TRUE));
    RwRenderStateSet(rwRENDERSTATESRCBLEND, RWRSTATE(rwBLENDSRCALPHA));
    RwRenderStateSet(rwRENDERSTATEDESTBLEND, RWRSTATE(rwBLENDINVSRCALPHA));
    RwRenderStateSet(rwRENDERSTATEFOGENABLE, RWRSTATE(rwRENDERSTATENARENDERSTATE));
    RwRenderStateSet(rwRENDERSTATECULLMODE, RWRSTATE(rwCULLMODECULLNONE));

    //((void (*)()) (g_libGTASA + 0x51CFF0))(); // CHud::DrawRadar
    //CHook::CallFunction<void>("_ZN4CHud14DrawScriptTextEh", true);
    const bool hideHud = Hud::g.hideAll.load() || InventoryIsOpenNow() || GarageIsOpenNow() || OrgPanelWidget::IsOpen();   // jogador congelado (cutscene): nenhuma HUD
    if (!hideHud)
    {
        if (!Hud::g.photoCam.load())   // Camera do celular aberta: sem radar/icones nativos (os botoes de toque continuam)
            CHook::CallFunction<void>("_ZN4CHud4DrawEv");   // radar, moldura do mapa, icones nativos
        //	GPS::Draw();
        //
        ((void(*)(bool) )(g_libGTASA + 0x36FB00) )(false); // CTouchInterface::DrawAll (botoes de toque: pular, mira, etc.)
    }

    CHook::CallFunction<void>("_Z12emu_GammaSeth", 1);

    ((void (*)(bool)) (g_libGTASA + 0x66B678))(1u); // CMessages::Display - gametext
    ((void (*)(bool)) (g_libGTASA + 0x6CCEA0))(1u); // CFont::RenderFontBuffer
    CHook::CallFunction<void>("_Z12emu_GammaSeth", 0);

    if(pNetGame)
    {
        CTextDrawPool* pTextDrawPool = pNetGame->GetTextDrawPool();
        if(pTextDrawPool && !hideHud) pTextDrawPool->Draw();
    }

    if (pUI) pUI->render();
}

/* =============================================================================== */

int (*CRadar__SetCoordBlip)(int r0, float X, float Y, float Z, int r4, int r5, char* name);
int CRadar__SetCoordBlip_hook(int r0, float X, float Y, float Z, int r4, int r5, char* name)
{
	if(pNetGame && !strncmp(name, "CODEWAY", 7))
	{
		float fFindZ = CWorld::FindGroundZForCoord(X, Y) + 1.5f;

		if(pNetGame->GetGameState() != GAMESTATE_CONNECTED) return 0;

		RakNet::BitStream bsSend;
		bsSend.Write(X);
		bsSend.Write(Y);
		bsSend.Write(fFindZ);
		pNetGame->GetRakClient()->RPC(&RPC_MapMarker, &bsSend, HIGH_PRIORITY, RELIABLE, 0, false, UNASSIGNED_NETWORK_ID, nullptr);
	}

	return CRadar__SetCoordBlip(r0, X, Y, Z, r4, r5, name);
}

/* =============================================================================== */

void(*CRadar_DrawRadarGangOverlay)(uint32_t unk);
void CRadar_DrawRadarGangOverlay_hook(uint32_t unk)
{
	if (pNetGame)
	{
		CGangZonePool *pGangZonePool = pNetGame->GetGangZonePool();
		if (pGangZonePool) {
			pGangZonePool->Draw(unk);
		}
	}
}

/* =============================================================================== */

typedef struct {
    CVector     vecPosObject;
    CQuaternion m_qRotation;
    int32       wModelIndex;
    union {
        struct { // CFileObjectInstanceType
            uint32 m_nAreaCode : 8;
            uint32 m_bRedundantStream : 1;
            uint32 m_bDontStream : 1; // Merely assumed, no countercheck possible.
            uint32 m_bUnderwater : 1;
            uint32 m_bTunnel : 1;
            uint32 m_bTunnelTransition : 1;
            uint32 m_nReserved : 19;
        };
        uint32 m_nInstanceType;
    };
    int32 m_nLodInstanceIndex; // -1 - without LOD model
} stLoadObjectInstance;
VALIDATE_SIZE(stLoadObjectInstance, 0x28);

extern int iBuildingToRemoveCount;
extern REMOVEBUILDING_DATA BuildingToRemove[1000];

int (*CFileLoader__LoadObjectInstance)(stLoadObjectInstance *thiz);
int CFileLoader__LoadObjectInstance_hook(stLoadObjectInstance *thiz) {
	if (thiz) {
		if (iBuildingToRemoveCount >= 1) {
			for (int i = 0; i < iBuildingToRemoveCount; i++)
			{
				float fDistance = GetDistance(BuildingToRemove[i].vecPos, thiz->vecPosObject);
				if (fDistance <= BuildingToRemove[i].fRange) {
					if (BuildingToRemove[i].dwModel == -1 || thiz->wModelIndex == (uint16_t) BuildingToRemove[i].dwModel) {
						thiz->wModelIndex = 19300;
                        //thiz->vecPosObject = 0.0f;
						break;
					}
				}
			}
		}
	}

	return CFileLoader__LoadObjectInstance(thiz);
}

extern int iBuildingToRemoveCount;
extern std::list<REMOVE_BUILDING_DATA> RemoveBuildingData;
void (*CEntity_Render)(CEntityGTA* pEntity);
int g_iLastRenderedObject;
void CEntity_Render_hook(CEntityGTA* pEntity)
{
    if(iBuildingToRemoveCount > 0)       // era > 1: a 1a remocao nunca valia
    {
        if(pEntity && *(uintptr_t*)pEntity != g_libGTASA+0x8300A0 && !pNetGame->GetObjectPool()->GetObjectFromGtaPtr(pEntity))
        {
            for (auto &entry : RemoveBuildingData)
            {
                float fDistance = GetDistance(entry.vecPos, pEntity->GetMatrix().m_pos);
                if(fDistance <= entry.fRange)
                {
                    if((entry.usModelIndex == 0xFFFF && (pEntity->IsBuilding() || pEntity->IsDummy())) || pEntity->GetModelId() == entry.usModelIndex)   // 0xFFFF = qualquer predio (nunca ped/veiculo)
                    {
                        pEntity->m_bUsesCollision = 0;
                        pEntity->m_bCollisionProcessed = 0;
                        return;
                    }
                }
            }
        }
    }
    g_iLastRenderedObject = pEntity->GetModelId();
    CorpTex::RenderScope corpScope(pEntity);   // so atua em ped com /corp ativo (fast path: 1 load atomico)
    CEntity_Render(pEntity);
}

/* =============================================================================== */

/* =============================================================================== */

void (*CObject_Render)(CObjectGta* thiz);
void CObject_Render_hook(CObjectGta* thiz)
{
	CObjectGta *object = thiz;
	if(pNetGame && object != 0)
	{
		CObject *pObject = pNetGame->GetObjectPool()->FindObjectFromGtaPtr(object);
		if(pObject && pObject->m_pEntity)
		{
			RwObject* rwObject = (RwObject*)pObject->m_pEntity->m_pRwObject;
			if(rwObject)
			{
				// SetObjectMaterial
				if(pObject->m_bHasMaterial || pObject->m_bHasMaterialText)
				{
					RwFrameForAllObjects((RwFrame*)rwObject->parent, (RwObject *(*)(RwObject *, void *))ObjectMaterialCallBack, pObject);
					//RpAtomic* atomic = (RpAtomic*)object->m_pRwAtomic;
					//RpGeometryForAllMaterials(atomic->geometry, ObjectMaterialCallBack, (void*)pObject);
				}
				// SetObjectMaterialText
				if(pObject->m_bHasMaterialText)
                {
                    RwFrameForAllObjects((RwFrame*)rwObject->parent, (RwObject *(*)(RwObject *, void *))ObjectMaterialTextCallBack, pObject);
                    //RpAtomic* atomic = (RpAtomic*)object->m_pRwAtomic;
                    //RpGeometryForAllMaterials(atomic->geometry, ObjectMaterialTextCallBack, (void*)pObject);
                }
			}


		}

        CObject_Render(object);
	}

    //((void (*)(void))(g_libGTASA + 0x6F6664))();
    //((void (*)(void))(g_libGTASA + 0x5D1F5C + 1))();
}

/*((void (*)(void))(g_libGTASA + 0x5D1F48 + 1))();
				CObject_Render(thiz);
				// ActivateDirectional
				((void (*)(void))(g_libGTASA + 0x5D1F5C + 1))();*/
/* =============================================================================== */

/* =============================================================================== */

bool NotifyEnterVehicle(CVehicleGTA *_pVehicle)
{
	if(!pNetGame) {
		return false;
	}

	CVehiclePool *pVehiclePool = pNetGame->GetVehiclePool();
	if(!pVehiclePool) {
		return false;
	}

	CVehicle *pVehicle = nullptr;
	VEHICLEID VehicleID = pVehiclePool->FindIDFromGtaPtr(_pVehicle);

	if(VehicleID <= 0 || VehicleID >= MAX_VEHICLES) {
		return false;
	}

	if(!pVehiclePool->GetSlotState(VehicleID)) {
		return false;
	}

	pVehicle = pVehiclePool->GetAt(VehicleID);
	if(!pVehicle) {
		return false;
	}

	CLocalPlayer *pLocalPlayer = pNetGame->GetPlayerPool()->GetLocalPlayer();

	if(pLocalPlayer) {
		FLog("Vehicle ID: %d", VehicleID);
		pLocalPlayer->SendEnterVehicleNotification(VehicleID, false);
	}

	return true;
}

int (*TaskEnterVehicle)(uintptr_t a1, uintptr_t a2);
int TaskEnterVehicleHook(uintptr_t a1, uintptr_t a2)
{
    if(!NotifyEnterVehicle((CVehicleGTA*)a1)) {
        return false;
    }

    // CTask::operator new
    uintptr_t pTask = ((uintptr_t (*)(void))(g_libGTASA + 0x5D7414))();

    // CTaskComplexEnterCarAsDriver::CTaskComplexEnterCarAsDriver
    ((void (__fastcall *)(uintptr_t, uintptr_t))(g_libGTASA + 0x6007E0))(pTask, a1);

    // CTaskManager::SetTask
    ((int (__fastcall *)(uintptr_t, uintptr_t, int, int))(g_libGTASA + 0x64E084))(a2, pTask, 3, 0);

    return true;
}

void (*CTaskComplexLeaveCar)(uintptr_t** thiz, CVehicleGTA* pVehicle, int iTargetDoor, int iDelayTime, bool bSensibleLeaveCar, bool bForceGetOut);
void CTaskComplexLeaveCar_hook(uintptr_t** thiz, CVehicleGTA* pVehicle, int iTargetDoor, int iDelayTime, bool bSensibleLeaveCar, bool bForceGetOut)
{
	uintptr_t dwRetAddr = 0;
	__asm__ volatile ("mov %0, lr" : "=r" (dwRetAddr));
	dwRetAddr -= g_libGTASA;

	if (dwRetAddr == 0x409A42+1 || dwRetAddr == 0x40A818+1)
	{
		CPedGTA* pLocalGtaPed = (CPedGTA*)GamePool_FindPlayerPed();
		if (pNetGame && pVehicle && pLocalGtaPed && (CVehicleGTA*)pLocalGtaPed->pVehicle == pVehicle)
		{
			CVehiclePool* pVehiclePool = pNetGame->GetVehiclePool();
			CPlayerPool* pPlayerPool = pNetGame->GetPlayerPool();
			CLocalPlayer* pLocalPlayer = pPlayerPool ? pPlayerPool->GetLocalPlayer() : nullptr;
			VEHICLEID VehicleID = pVehiclePool ? pVehiclePool->FindIDFromGtaPtr((CVehicleGTA*)pLocalGtaPed->pVehicle) : INVALID_VEHICLE_ID;
			if (VehicleID != INVALID_VEHICLE_ID && pLocalPlayer && pLocalPlayer->GetPlayerPed())
			{
				CVehicle* pNetVeh = pVehiclePool->GetAt(VehicleID);
				if (pNetVeh && pNetVeh->m_pVehicle)
				{
					if (pNetVeh->IsATrainPart())
					{
						RwMatrix mat = pNetVeh->m_pVehicle->GetMatrix().ToRwMatrix();
						pLocalPlayer->GetPlayerPed()->RemoveFromVehicleAndPutAt(mat.pos.x + 2.5f, mat.pos.y + 2.5f, mat.pos.z);
					}
					else
					{
						pLocalPlayer->SendExitVehicleNotification(VehicleID);
					}
				}
			}
		}
	}

	(*CTaskComplexLeaveCar)(thiz, pVehicle, iTargetDoor, iDelayTime, bSensibleLeaveCar, bForceGetOut);
}

/* =============================================================================== */

uint32_t CRadar__GetRadarTraceColor(uint32_t color, uint8_t bright, uint8_t friendly)
{
    return TranslateColorCodeToRGBA(color);
}

// -------------------------------------------------------------------------------------
//  Blip do destino do GPS no minimapa (o "ponto preto"): CRadar::DrawCoordBlip escolhe o tipo de altura
//  (0 = abaixo do jogador -> triangulo para baixo, 1 = acima -> triangulo para cima, 2 = mesmo nivel -> quadrado)
//  comparando o Z do blip com o Z do jogador (-2 / +4). O destino do GPS quase nunca tem o mesmo Z do jogador,
//  entao o blip dourado virava um triangulo preto preso na borda. Para o blip do GPS (cor 1006 = 0xE2C063)
//  forcamos o tipo 2 (quadrado dourado, como um marcador normal). Outros blips ficam intactos.
//  Diagnostico: as primeiras chamadas diferentes vao para o samp_log.txt ([MINIMAPA] blip ...).
// -------------------------------------------------------------------------------------
void (*CRadar__ShowRadarTraceWithHeight)(float x, float y, uint32_t size, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t type);
void CRadar__ShowRadarTraceWithHeight_hook(float x, float y, uint32_t size, uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint8_t type)
{
    // O blip criado por script guarda o CODIGO da cor (ex.: 1006 = 0x3EE), e o jogo o le como RGBA -> r=g=0, b=3, a=0xEE = preto.
    // Codigos > 8 e < 0x400 (r=g=0, b<=3) sao traduzidos aqui com a mesma tabela do SA-MP (TranslateColorCodeToRGBA).
    const uint32_t code = ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | a;
    bool gps = (r == 0xE2 && g == 0xC0 && b == 0x63);
    if (r == 0 && g == 0 && b <= 3 && code > 8 && code < 0x400)
    {
        gps = (code == 1006);
        const uint32_t rgba = TranslateColorCodeToRGBA(code);
        static int s_tr = 0;
        if (s_tr < 6) { s_tr++; FLog("[MINIMAPA] cor do blip %u -> %08X", code, rgba); }
        r = (uint8_t)(rgba >> 24); g = (uint8_t)(rgba >> 16); b = (uint8_t)(rgba >> 8); a = 0xFF;
    }
    static int s_log = 0;
    if (s_log < 12 && (gps || type != 2)) { s_log++; FLog("[MINIMAPA] blip x=%.3f y=%.3f size=%u rgba=%02X%02X%02X%02X tipo=%u gps=%d", x, y, size, r, g, b, a, (unsigned)type, (int)gps); }
    if (gps && MiniRoute::gEnabled.load()) type = 2;
    CRadar__ShowRadarTraceWithHeight(x, y, size, r, g, b, a, type);
}

uint32_t CHudColours__GetIntColour(uintptr* thiz, uint8 colour_id)
{
    return TranslateColorCodeToRGBA(colour_id);
}

/* =============================================================================== */

// -------------------------------------------------------------------------------------
//  Menu de pausa NATIVO (MobileMenu): desativado. Todos os caminhos que o abrem
//  (Voltar, botao Pause, app minimizado -> AndroidPause) passam por MobileMenu::InitForPause,
//  que e quem monta a tela de pausa. Sem ela nada e desenhado/aberto; o jogo NAO e pausado
//  por nos e a conexao com o servidor segue ativa. Mude para false para reverter.
//  ATENCAO: nao validado em aparelho (sem NDK/aparelho neste ambiente) -- ver relatorio.
// -------------------------------------------------------------------------------------
static const bool kDisableNativePauseMenu = CTimer::kNativePauseMenuDisabled;

void (*MobileMenu__InitForPause)(void* thiz);
void MobileMenu__InitForPause_hook(void* thiz)
{
	if (kDisableNativePauseMenu)
	{
		static int s_log = 0;
		if (s_log++ < 5) FLog("[MaximoMenu] MobileMenu::InitForPause bloqueado (menu nativo desativado)");
		return;
	}
	MobileMenu__InitForPause(thiz);
}

// Marcas de derrapagem: opcao "Marcas de derrapagem" do menu Maximo RP.
void (*CSkidmarks__Render)();
void CSkidmarks__Render_hook()
{
	if (!MaximoMenu::SkidmarksEnabled()) return;
	CSkidmarks__Render();
}

// Toque no MINIMAPA (disco do radar do HUD) abre o /mapa. O dedo que comeca no minimapa e do minimapa (nao gira a camera).
static bool MiniMapTouch(int type, int num, int posX, int posY)
{
	static MiniMapTap::Tracker s_trk;
	using namespace std::chrono;
	const int64_t now = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
	const ImVec2 scr = pUI ? pUI->displaySize() : ImVec2(0, 0);
	const float gw = RsGlobal ? (float)RsGlobal->maximumWidth : 0.0f, gh = RsGlobal ? (float)RsGlobal->maximumHeight : 0.0f;
	bool valid = (scr.x > 1.0f && scr.y > 1.0f && gw > 1.0f && gh > 1.0f) && (now - MiniMapTap::gStamp.load()) <= MiniMapTap::kFreshMs;
	bool blocked = !pNetGame || (pUI && ((pUI->keyboard() && pUI->keyboard()->visible()) || (pUI->dialog() && pUI->dialog()->visible()) ||
	               (pUI->spawn() && pUI->spawn()->visible()) || (pUI->splashscreen() && pUI->splashscreen()->visible()) ||
	               (pUI->playertablist() && pUI->playertablist()->visible())));
	if (blocked) valid = false;
	// toque (px da tela) -> unidades do jogo (mesmo espaco do retangulo do radar)
	const float ux = (float)posX * gw / std::max(1.0f, scr.x), uy = (float)posY * gh / std::max(1.0f, scr.y);
	const MiniMapTap::Rect r{ MiniMapTap::gL.load(), MiniMapTap::gT.load(), MiniMapTap::gR.load(), MiniMapTap::gB.load() };
	if (valid) valid = MiniMapTap::RectOk(r, gw, gh);
	extern volatile bool g_bTouchCancel;
	bool open = false;
	const bool mine = s_trk.OnTouch(type, num, ux, uy, valid, r, now, g_bTouchCancel, open);
	if (open) WorldMapWidget::Open();
	return mine;
}

void (*AND_TouchEvent)(int type, int num, int posX, int posY);
void AND_TouchEvent_hook(int type, int num, int posX, int posY)
{
	// Menu Maximo RP aberto: ele reivindica TODOS os toques (ate o UP/CANCEL de cada dedo).
	// Ao abrir, solta primeiro os dedos que o jogo ainda considera pressionados.
	// Inventario Maximo RP: mesmo esquema do menu (consome todos os toques enquanto aberto).
	if (InventoryUI::ConsumeFlushRequest())
	{
		for (int i = 0; i < 3; i++)
			AND_TouchEvent(1, i, 0, 0);
	}
	if (InventoryUI::HandleRawTouch(type, num, posX, posY))
		return;
	// Mapa aberto Maximo RP: mesmo esquema.
	if (WorldMapWidget::ConsumeFlushRequest())
	{
		for (int i = 0; i < 3; i++)
			AND_TouchEvent(1, i, 0, 0);
	}
	if (WorldMapWidget::HandleRawTouch(type, num, posX, posY))
		return;
	// Provador (/provador): mesmo esquema; consome todos os toques enquanto aberto.
	if (Provador::ConsumeFlushRequest())
	{
		for (int i = 0; i < 3; i++)
			AND_TouchEvent(1, i, 0, 0);
	}
	if (Provador::HandleRawTouch(type, num, posX, posY))
		return;
	// Gerenciador de Grupo (/grupo, aberto pelo servidor): mesmo esquema; consome todos os toques enquanto aberto.
	if (OrgPanelWidget::ConsumeFlushRequest())
	{
		for (int i = 0; i < 3; i++)
			AND_TouchEvent(1, i, 0, 0);
	}
	if (OrgPanelWidget::HandleRawTouch(type, num, posX, posY))
		return;
	// Agencia de Empregos (aberta pelo servidor): mesmo esquema; consome todos os toques enquanto aberta.
	if (JobsUI::ConsumeFlushRequest())
	{
		for (int i = 0; i < 3; i++)
			AND_TouchEvent(1, i, 0, 0);
	}
	if (JobsUI::HandleRawTouch(type, num, posX, posY))
		return;
	// Maximo OS (tablet): consome todos os toques enquanto aberto; mesmo esquema do menu.
	if (MaximoOSWidget::ConsumeFlushRequest())
	{
		for (int i = 0; i < 3; i++)
			AND_TouchEvent(1, i, 0, 0);
	}
	if (MaximoOSWidget::HandleRawTouch(type, num, posX, posY))
		return;
	// Painel /carregarhud (ajuste do carregar): so captura o dedo que COMECA dentro do painel.
	if (CarryTuner::HandleRawTouch(type, num, posX, posY))
		return;
	// Menu de acoes ao tocar em jogador/actor (Carregar...): captura so o dedo que COMECA dentro do menu aberto.
	if (TargetMenu::HandleRawTouch(type, num, posX, posY))
		return;
	// Painel /celofs (ajuste do celular na mao): so captura o dedo que COMECA dentro do painel (esquerda, acima do joystick).
	if (CelOfsPanel::HandleRawTouch(type, num, posX, posY))
		return;
	if (MaskOfsPanel::HandleRawTouch(type, num, posX, posY))
		return;
	// Celular: so captura o dedo que COMECA dentro do aparelho; o resto (joystick/camera) segue para o jogo.
	if (PhoneWidget::HandleRawTouch(type, num, posX, posY))
		return;
	if (MaximoMenu::ConsumeFlushRequest())
	{
		for (int i = 0; i < 3; i++)
			AND_TouchEvent(1, i, 0, 0);
	}
	if (MaximoMenu::HandleRawTouch(type, num, posX, posY))
		return;
	// Tela de escolha de controles (CLASSICO x MODERNO): consome tudo enquanto aberta.
	if (ControlsSelector::ConsumeFlushRequest())
	{
		for (int i = 0; i < 3; i++)
			AND_TouchEvent(1, i, 0, 0);
	}
	if (ControlsSelector::HandleRawTouch(type, num, posX, posY))
		return;

	// imgui
	//bool bRet = pUI->OnTouchEvent(type, num, posX, posY);
	if (pGame->IsGamePaused())
		return AND_TouchEvent(type, num, posX, posY);

	if (pUI != nullptr)
	{
		// Seletor de armas: o dedo que comecou no botao (ou na roda aberta) pertence a ele e nao
		// segue para o jogo (camera/joystick) nem para os outros widgets.
		if (pUI->weaponbar() && pUI->weaponbar()->onRawTouch(type, num, posX, posY))
			return;
		// Botao P2 (passageiro): idem, o dedo que comeca nele nao vai para o jogo
		if (pUI->passengerbutton() && pUI->passengerbutton()->onRawTouch(type, num, posX, posY))
			return;
		// Minimapa: tocar abre o /mapa
		if (MiniMapTouch(type, num, posX, posY))
			return;
		// Controles MODERNOS (joystick + botoes): so atuam com o modo moderno a pe; o dedo de um controle nao vai para o jogo.
		// Com o modo CLASSICO isto retorna false de imediato e o fluxo abaixo fica exatamente como era.
		const bool modernMine = ModernControls::onRawTouch(type, num, posX, posY);
		{   // Mira arrastavel: toques sinteticos do dedo do Ataque -> camera/mira nativas (so existem com o moderno + opcao ligada)
			ModernControls::AimTouch at[8];
			const int n = ModernControls::DrainAimTouches(at, 8);
			for (int i = 0; i < n; i++)
				if (pGame->IsGameInputEnabled()) AND_TouchEvent(at[i].type, at[i].num, at[i].x, at[i].y);
		}
		if (modernMine)
			return;
		// Botao de pulo proprio (hud_crouch): o dedo que cai nele nao vai para o jogo
		if (pUI->jumpbutton() && pUI->jumpbutton()->onRawTouch(type, num, posX, posY))
			return;

		TargetMenu::ObserveTouch(type, num, posX, posY);       // toque curto em jogador/actor -> menu (nao consome)
		JobsUI::ObserveWorldTouch(type, num, posX, posY);     // toque curto na recepcionista (actor) -> RPC 246; nao consome
		switch (type)
		{
			case 2: // push
				pUI->touchEvent(ImVec2(posX, posY), TouchType::push);
				break;

			case 3: // move
				pUI->touchEvent(ImVec2(posX, posY), TouchType::move);
				break;

			case 1: // pop
				pUI->touchEvent(ImVec2(posX, posY), TouchType::pop);
				break;
		}

        if (pUI->keyboard()->visible() || pUI->dialog()->visible()) {
            AND_TouchEvent(1, 0, 0, 0);
            return;
        }
        else
        {
            if (pNetGame && pNetGame->GetTextDrawPool())
            {
                if (!pNetGame->GetTextDrawPool()->onTouchEvent(type, num, posX, posY)) {
                    return AND_TouchEvent(1, 0, 0, 0);
                }
            }
        }
	}

	if (pGame->IsGameInputEnabled())
		AND_TouchEvent(type, num, posX, posY);
	else
		AND_TouchEvent(1, 0, 0, 0);
}

/* =============================================================================== */

/* =============================================================================== */

/* =============================================================================== */

uint32_t (*CPed__GetWeaponSkill)(CPedGTA *thiz);
uint32_t CPed__GetWeaponSkill_hook(CPedGTA *thiz)
{
	bool bWeaponSkillStored = false;

	dwCurPlayerActor = thiz;
	byteInternalPlayer = CWorld::PlayerInFocus;
	byteCurPlayer = FindPlayerNumFromPedPtr(dwCurPlayerActor);

	if(dwCurPlayerActor && byteCurPlayer != 0 && CWorld::PlayerInFocus == 0)
	{
		GameStoreLocalPlayerSkills();
		GameSetRemotePlayerSkills(byteCurPlayer);
		bWeaponSkillStored = true;
	}

	// CPed::GetWeaponSkill
	uint32_t result = (( uint32_t (*)(CPedGTA *, uint32_t))(g_libGTASA+0x4A55E2+1))(thiz, thiz->m_aWeapons[thiz->m_nActiveWeaponSlot].dwType);

	if(bWeaponSkillStored)
	{
		GameSetLocalPlayerSkills();
		bWeaponSkillStored = false;
	}

	return result;
}

/* =============================================================================== */

extern CPlayerPed* g_pCurrentFiredPed;
extern BULLET_DATA* g_pCurrentBulletData;

extern int g_iLagCompensationMode;

void SendBulletSync(CVector* vecOrigin, CVector* a2, CColPoint *colPoint, CEntityGTA** ppEntity)
{
    CMatrix mat1, mat2;

    static BULLET_DATA bulletData;
    memset(&bulletData, 0, sizeof(BULLET_DATA));

    bulletData.vecOrigin.x = vecOrigin->x;
    bulletData.vecOrigin.y = vecOrigin->y;
    bulletData.vecOrigin.z = vecOrigin->z;

    bulletData.vecPos.x = colPoint->m_vecPoint.x;
    bulletData.vecPos.y = colPoint->m_vecPoint.y;
    bulletData.vecPos.z = colPoint->m_vecPoint.z;

    if (ppEntity)
    {
        CEntityGTA* pEntity = *ppEntity;
        if (pEntity)
        {
            if (g_iLagCompensationMode != 0)
            {
                bulletData.vecOffset.x = colPoint->m_vecPoint.x - pEntity->m_matrix->m_pos.x;
                bulletData.vecOffset.y = colPoint->m_vecPoint.y - pEntity->m_matrix->m_pos.y;
                bulletData.vecOffset.z = colPoint->m_vecPoint.z - pEntity->m_matrix->m_pos.z;
            }
            else
            {
                memset(&mat1, 0, sizeof(CMatrix));
                memset(&mat2, 0, sizeof(CMatrix));
                // RwMatrixOrthoNormalize
                auto entMat = pEntity->GetMatrix().ToRwMatrix();
                RwMatrixOrthoNormalize(reinterpret_cast<RwMatrix *>(&mat2), &entMat);
                // RwMatrixInvert
                Invert(mat1, mat2);

                ProjectMatrix(&bulletData.vecOffset, &mat1, &colPoint->m_vecPoint);
            }

            bulletData.pEntity = pEntity;
        }
        else bulletData.vecOffset = 0;
    }

    pGame->FindPlayerPed()->ProcessBulletData(&bulletData);
}

extern bool g_customFire;
/* 0.3.7 */
uint32_t(*CWeapon__FireInstantHit)(CWeapon* thiz, CPedGTA* pFiringEntity, CVector* vecOrigin, CVector* muzzlePosn, CEntityGTA* targetEntity,
								  CVector* target, CVector* originForDriveBy, bool arg6, bool muzzle);
uint32_t CWeapon__FireInstantHit_hook(CWeapon* thiz, CPedGTA* pFiringEntity, CVector* vecOrigin, CVector* muzzlePosn, CEntityGTA* targetEntity,
									 CVector* target, CVector* originForDriveBy, bool arg6, bool muzzle)
{
	if (pNetGame && pNetGame->GetPlayerPool()->GetLocalPlayer()->GetPlayerPed()->m_pPed)		// CWeapon::Fire
    {
       	if(pFiringEntity != GamePool_FindPlayerPed())
			return muzzle;

		if(pNetGame)
		{
            pNetGame->GetPlayerPool()->ApplyCollisionChecking();
		}

		if(pGame)
		{
			CPlayerPed *pPlayerPed = pGame->FindPlayerPed();
			if(pPlayerPed)
				pPlayerPed->FireInstant();
		}

		if(pNetGame)
		{
            pNetGame->GetPlayerPool()->ResetCollisionChecking();
		}

		return muzzle;
    }

    return CWeapon__FireInstantHit(thiz, pFiringEntity, vecOrigin, muzzlePosn, targetEntity,
                                  target, originForDriveBy, arg6, muzzle);
}

bool g_bForceWorldProcessLineOfSight = false;
uint32_t (*CWeapon__ProcessLineOfSight)(CVector *vecOrigin, CVector *vecEnd, CVector *vecPos, CPedGTA **ppEntity, CWeapon *pWeaponSlot, CPedGTA **ppEntity2, bool b1, bool b2, bool b3, bool b4, bool b5, bool b6, bool b7);
uint32_t CWeapon__ProcessLineOfSight_hook(CVector *vecOrigin, CVector *vecEnd, CVector *vecPos, CPedGTA **ppEntity, CWeapon *pWeaponSlot, CPedGTA **ppEntity2, bool b1, bool b2, bool b3, bool b4, bool b5, bool b6, bool b7)
{
    uintptr_t dwRetAddr = 0;
    GET_LR(dwRetAddr);

    FLog("dwRetAddr CWeapon__ProcessLineOfSight_hook 0x%llx", dwRetAddr);

    if(dwRetAddr >= 0x701494 && dwRetAddr <= 0x702B18)
        g_bForceWorldProcessLineOfSight = true;

    return CWeapon__ProcessLineOfSight(vecOrigin, vecEnd, vecPos, ppEntity, pWeaponSlot, ppEntity2, b1, b2, b3, b4, b5, b6, b7);
}

uint32_t(*CWorld__ProcessLineOfSight)(CVector*, CVector*, CColPoint *colPoint, CEntityGTA**, bool, bool, bool, bool, bool, bool, bool, bool);
uint32_t CWorld__ProcessLineOfSight_hook(CVector* vecOrigin, CVector* vecEnd, CColPoint *colPoint, CEntityGTA** ppEntity,
										bool b1, bool b2, bool b3, bool b4, bool b5, bool b6, bool b7, bool b8)
{
    uintptr_t dwRetAddr = 0;
    GET_LR(dwRetAddr);

    if(dwRetAddr == 0x70253C || g_bForceWorldProcessLineOfSight)
    {
        g_bForceWorldProcessLineOfSight = false;
		//LOGI("CWorld_ProcessLineOfSight iLagCompensationMode: %d", g_iLagCompensationMode);
        static CVector vecPosPlusOffset;

		if (g_iLagCompensationMode != 2)
		{
			if (g_pCurrentFiredPed != pGame->FindPlayerPed())
			{
				if (g_pCurrentBulletData && g_pCurrentBulletData->pEntity)
				{
					if (*(uintptr_t*)(g_pCurrentBulletData->pEntity) != g_libGTASA+0x8300A0) // CPlaceable
					{
                        if (g_iLagCompensationMode)
                        {
                            vecPosPlusOffset.x = g_pCurrentBulletData->pEntity->GetPosition().x + g_pCurrentBulletData->vecOffset.x;
                            vecPosPlusOffset.y = g_pCurrentBulletData->pEntity->GetPosition().y + g_pCurrentBulletData->vecOffset.y;
                            vecPosPlusOffset.z = g_pCurrentBulletData->pEntity->GetPosition().z + g_pCurrentBulletData->vecOffset.z;
                        }
                        else
                        {
                            //FLog("vecPosPlusOffset %f %f %f", vecPosPlusOffset.x, vecPosPlusOffset.y, vecPosPlusOffset.z);
                            //FLog("pEntity->GetMatrix().m_up %f %f %f", g_pCurrentBulletData->pEntity->GetMatrix().m_up.x, g_pCurrentBulletData->pEntity->GetMatrix().m_up.y, g_pCurrentBulletData->pEntity->GetMatrix().m_up.z);
                            //FLog("g_pCurrentBulletData->vecOffset %f %f %f", g_pCurrentBulletData->vecOffset.x, g_pCurrentBulletData->vecOffset.y, g_pCurrentBulletData->vecOffset.z);
                            ProjectMatrix((CVector*)&vecPosPlusOffset, &g_pCurrentBulletData->pEntity->GetMatrix(), &g_pCurrentBulletData->vecOffset);
                            //vecPosPlusOffset.x = pEntity->GetMatrix().m_up.x * g_pCurrentBulletData->vecOffset.z + pEntity->GetMatrix().m_forward.x * g_pCurrentBulletData->vecOffset.y + pEntity->GetMatrix().m_right.x * g_pCurrentBulletData->vecOffset.x + pEntity->GetMatrix().m_pos.x;
                            //vecPosPlusOffset.y = pEntity->GetMatrix().m_up.y * g_pCurrentBulletData->vecOffset.z + pEntity->GetMatrix().m_forward.y * g_pCurrentBulletData->vecOffset.y + pEntity->GetMatrix().m_right.y * g_pCurrentBulletData->vecOffset.x + pEntity->GetMatrix().m_pos.y;
                            //vecPosPlusOffset.z = pEntity->GetMatrix().m_up.z * g_pCurrentBulletData->vecOffset.z + pEntity->GetMatrix().m_forward.z * g_pCurrentBulletData->vecOffset.y + pEntity->GetMatrix().m_right.z * g_pCurrentBulletData->vecOffset.x + pEntity->GetMatrix().m_pos.z;
                        }

                        vecEnd->x = vecPosPlusOffset.x - vecOrigin->x + vecPosPlusOffset.x;
                        vecEnd->y = vecPosPlusOffset.y - vecOrigin->y + vecPosPlusOffset.y;
                        vecEnd->z = vecPosPlusOffset.z - vecOrigin->z + vecPosPlusOffset.z;
					}
				}
			}
		}

		uint32_t result = CWorld__ProcessLineOfSight(vecOrigin, vecEnd, colPoint, ppEntity, b1, b2, b3, b4, b5, b6, b7, b8);

		if (g_iLagCompensationMode == 2)
		{
			if (g_pCurrentFiredPed == pGame->FindPlayerPed()) {
				SendBulletSync(vecOrigin, vecEnd, colPoint, ppEntity);
			}
			return result;
		}

		if (g_pCurrentFiredPed)
		{
			if (g_pCurrentFiredPed != pGame->FindPlayerPed())
			{
				if (g_pCurrentBulletData)
				{
					// CORRECAO (dano): o atirador (BULLET_SYNC) diz que acertou o ped LOCAL. Se o raio local nao tocou
					// o ped (hitbox da skin custom, lag), forca o acerto para o dano nativo + SendTakeDamageEvent ocorrerem.
					if (g_pCurrentBulletData->pEntity != nullptr && ppEntity && colPoint &&
						g_pCurrentBulletData->pEntity == (CEntityGTA*)GamePool_FindPlayerPed())
					{
						CPedGTA* pLocalHit = GamePool_FindPlayerPed();
						if (*ppEntity != (CEntityGTA*)pLocalHit)
						{
							FLog("[TIRO] raio nao tocou o ped local: forcando acerto (result=%u)", (unsigned)result);
							*ppEntity = (CEntityGTA*)pLocalHit;
							colPoint->m_vecPoint.x = vecPosPlusOffset.x;
							colPoint->m_vecPoint.y = vecPosPlusOffset.y;
							colPoint->m_vecPoint.z = vecPosPlusOffset.z;
							colPoint->m_vecNormal.x = vecOrigin->x - vecPosPlusOffset.x;
							colPoint->m_vecNormal.y = vecOrigin->y - vecPosPlusOffset.y;
							colPoint->m_vecNormal.z = vecOrigin->z - vecPosPlusOffset.z;
							float nl = sqrtf(colPoint->m_vecNormal.x*colPoint->m_vecNormal.x + colPoint->m_vecNormal.y*colPoint->m_vecNormal.y + colPoint->m_vecNormal.z*colPoint->m_vecNormal.z);
							if (nl > 0.0001f) { colPoint->m_vecNormal.x /= nl; colPoint->m_vecNormal.y /= nl; colPoint->m_vecNormal.z /= nl; }
							colPoint->m_nPieceTypeB = 3; // PED_PIECE_TORSO
							result = 1;
						}
						else FLog("[TIRO] raio tocou o ped local normalmente");
					}
					if (g_pCurrentBulletData->pEntity == nullptr)
					{
                        CPedGTA* pLocalPed = GamePool_FindPlayerPed();
						if (*ppEntity == GamePool_FindPlayerPed() ||
                                pLocalPed->IsInVehicle() && *ppEntity == pLocalPed->pVehicle)
						{
							result = 0;
							*ppEntity = nullptr;
                            colPoint->m_vecPoint.x = 0.0f;
                            colPoint->m_vecPoint.y = 0.0f;
                            colPoint->m_vecPoint.z = 0.0f;
							return result;
						}
					}
				}
			}
			else {
				SendBulletSync(vecOrigin, vecEnd, colPoint, ppEntity);
			}
		}

		return result;
	}

	return CWorld__ProcessLineOfSight(vecOrigin, vecEnd, colPoint, ppEntity, b1, b2, b3, b4, b5, b6, b7, b8);
}
// 0.3.7
uint32_t(*CWeapon__FireSniper)(CWeapon* thiz, CPedGTA* pFiringEntity, CEntityGTA* victim, CVector* target);
uint32_t CWeapon__FireSniper_hook(CWeapon* thiz, CPedGTA* pFiringEntity, CEntityGTA* victim, CVector* target)
{
	if (pFiringEntity == GamePool_FindPlayerPed())
	{
		if (pGame)
		{
			CPlayerPed* pPlayerPed = pGame->FindPlayerPed();
			if (pPlayerPed) {
				pPlayerPed->FireInstant();
			}
		}
	}

	return true;
}
// 0.3.7
bool(*CBulletInfo_AddBullet)(CEntityGTA* creator, int weaponType, CVector pos, CVector velocity);
bool CBulletInfo_AddBullet_hook(CEntityGTA* creator, int weaponType, CVector pos, CVector velocity)
{
	velocity.x *= 50.0f;
	velocity.y *= 50.0f;
	velocity.z *= 50.0f;

	CBulletInfo_AddBullet(creator, weaponType, pos, velocity);

	// CBulletInfo::Update
	CHook::CallFunction<void>("_ZN11CBulletInfo6UpdateEv");
	return true;
}

#pragma pack(push, 1)
struct CPedDamageResponseCalculator
{
    CPedGTA* m_pDamager;
	float m_fDamageFactor;
	int m_pedPieceType;
	int m_weaponType;
};
#pragma pack(pop)
// 0.3.7
bool ComputeDamageResponse(CPedDamageResponseCalculator* calculator, CPedGTA* pPed)
{
    CPedGTA* pGamePed = GamePool_FindPlayerPed();
	bool isLocalPed = false;

	if (!pNetGame) return false;
	if (!pGamePed || !pPed || !calculator) return false;   // CORRECAO: ponteiros invalidos

    CPedGTA* pDamager = calculator->m_pDamager;
	{
		// CORRECAO (dano): este teste devolvia 'true' (= ignora o dano) para QUALQUER agressor que nao fosse o jogador local,
		// porque IsValidGamePed(pGamePed) confere o ped LOCAL (sempre valido). Assim o tiro de outro jogador no ped local
		// nunca virava SendTakeDamageEvent: o servidor nao recebia OnPlayerTakeDamage e a vida nao descia.
		// Agora so se deixa passar "jogador remoto atingindo o ped local"; todo o resto segue ignorado, como antes.
		const bool damagerIsLocal = (pDamager == pGamePed);
		const bool victimIsLocal = (pPed == pGamePed);
		const PLAYERID damagerId = (!damagerIsLocal && pDamager) ? FindPlayerIDFromGtaPtr(pDamager) : INVALID_PLAYER_ID;
		if (DamageRules::Ignore(damagerIsLocal, victimIsLocal, damagerId != INVALID_PLAYER_ID))
			return true;
		if (!damagerIsLocal) FLog("[DANO] jogador %d me acertou: fator=%.2f arma=%d parte=%d", (int)damagerId,
			calculator->m_fDamageFactor, calculator->m_weaponType, calculator->m_pedPieceType);
	}

	if (pPed == pGamePed) {
		isLocalPed = true;
	}
	else if (pDamager != pGamePed) {
		return false;
	}

	CPlayerPool* pPlayerPool = pNetGame->GetPlayerPool();
	CLocalPlayer* pLocalPlayer = pPlayerPool->GetLocalPlayer();
	PLAYERID PlayerID;

	if (isLocalPed)
	{
		PlayerID = (pDamager ? FindPlayerIDFromGtaPtr(pDamager) : INVALID_PLAYER_ID);
		{ extern void DanoFallback_NativeEvent(PLAYERID); DanoFallback_NativeEvent(PlayerID); }   // baixa 1 tiro pendente da garantia de dano (net/localplayer.cpp)
		pLocalPlayer->SendTakeDamageEvent(PlayerID,
										  calculator->m_fDamageFactor,
										  calculator->m_weaponType,
										  calculator->m_pedPieceType);
	}
	else
	{
		PlayerID = FindPlayerIDFromGtaPtr(pPed);
		if (PlayerID != INVALID_PLAYER_ID)
		{
			pLocalPlayer->SendGiveDamageEvent(PlayerID,
											  calculator->m_fDamageFactor,
											  calculator->m_weaponType,
											  calculator->m_pedPieceType);
			CRemotePlayer* pVictimRp = pPlayerPool->GetAt(PlayerID);   // CORRECAO: GetAt pode ser nulo
			if (pVictimRp && pVictimRp->IsNPC())
				return true;
		}
		else
		{
			PLAYERID ActorID = FindActorIDFromGtaPtr(pPed);
			if (ActorID != INVALID_PLAYER_ID) {
				pLocalPlayer->SendGiveDamageEvent(ActorID,
												  calculator->m_fDamageFactor,
												  calculator->m_weaponType,
												  calculator->m_pedPieceType);
				return true;
			}
		}
	}


	// :check_friendly_fire
	if (!pNetGame->m_pNetSet->bFriendlyFire)
		return false;
	uint8_t byteTeam = pPlayerPool->GetLocalPlayer()->m_byteTeam;
	if (byteTeam == NO_TEAM ||
		PlayerID == INVALID_PLAYER_ID ||
		!pPlayerPool->GetAt(PlayerID) ||
		pPlayerPool->GetAt(PlayerID)->m_byteTeam != byteTeam) {
		return false;
	}

	return true;
}

// 0.3.7
void (*CPedDamageResponseCalculator__ComputeDamageResponse)(CPedDamageResponseCalculator* thiz, CPedGTA* pPed, uintptr_t* a3, uint32_t a4);
void CPedDamageResponseCalculator__ComputeDamageResponse_hook(CPedDamageResponseCalculator* thiz, CPedGTA* pPed, uintptr_t *a3, uint32_t a4)
{
	if (thiz == nullptr || pPed == nullptr || a3 == nullptr) return;

    if (ComputeDamageResponse(thiz, pPed))
        return;

	CPedDamageResponseCalculator__ComputeDamageResponse(thiz, pPed, a3, a4);
}

void (*CRenderer_RenderEverythingBarRoads)();
void CRenderer_RenderEverythingBarRoads_hook() {

	CRenderer_RenderEverythingBarRoads();

	if (pNetGame) {
		CObjectPool* pObjectPool = pNetGame->GetObjectPool();
		if (pObjectPool) {
			for (OBJECTID i = 0; i < MAX_OBJECTS; i++) {
				CObject* pObject = pObjectPool->GetAt(i);
				if (pObject && pObject->m_bForceRender) {
                    // CEntity::PreRender
                    ((void (*)(CEntityGTA*))(*(void**)(pObject->m_pEntity + 0x48*2)))(pObject->m_pEntity);

                    // CRenderer::RenderOneNonRoad
                    ((void (*)(CEntityGTA*))(g_libGTASA+ 0x4F56E0))(pObject->m_pEntity);
				}
			}
		}
	}
}

#include "CFPSFix.h"
#include "ES2VertexBuffer.h"
#include "RQ_Commands.h"
#include "Pickups.h"
#include "TimeCycle.h"
#include "game/Pipelines/CustomCar/CustomCarEnvMapPipeline.h"
#include "game/Pipelines/CustomBuilding/CustomBuildingDNPipeline.h"
#include "COcclusion.h"
#include "RealTimeShadowManager.h"
#include "game/Widgets/WidgetGta.h"

CFPSFix g_fps;

void (*ANDRunThread)(void* a1);
void ANDRunThread_hook(void* a1)
{
	g_fps.PushThread(gettid());

	ANDRunThread(a1);
}

static constexpr float ar43 = 4.0f/3.0f;
float *ms_fAspectRatio;
void (*DrawCrosshair)(uintptr_t* thiz);
void DrawCrosshair_hook(uintptr_t* thiz)
{
	float save1 = CCamera::m_f3rdPersonCHairMultX;
	CCamera::m_f3rdPersonCHairMultX = 0.530f - (*ms_fAspectRatio - ar43) * 0.01125f;

	float save2 = CCamera::m_f3rdPersonCHairMultY;
	CCamera::m_f3rdPersonCHairMultY = 0.400f + (*ms_fAspectRatio - ar43) * 0.03600f;

	DrawCrosshair(thiz);

	CCamera::m_f3rdPersonCHairMultX = save1;
	CCamera::m_f3rdPersonCHairMultY = save2;
}

CVector& (*FindPlayerSpeed)(int a1);
CVector& FindPlayerSpeed_hook(int a1)
{
	uintptr_t dwRetAddr = 0;
	__asm__ volatile ("mov %0, lr":"=r" (dwRetAddr));
	dwRetAddr -= g_libGTASA;

	if(dwRetAddr == 0x43E1F6 + 1)
	{
		if(pNetGame)
		{
			CPlayerPed *pPlayerPed = pGame->FindPlayerPed();
			if(pPlayerPed &&
			   pPlayerPed->IsInVehicle() &&
			   pPlayerPed->IsAPassenger())
			{
				CVector vec = CVector(-1.0f);
				return vec;
			}
		}
	}

	return FindPlayerSpeed(a1);
}

int (*RwFrameAddChild)(uintptr_t a1, uintptr_t a2);
int RwFrameAddChild_hook(uintptr_t a1, uintptr_t a2)
{
	if(a1 == 0 || a2 == 0) return 0;
	return RwFrameAddChild(a1, a2);
}

int iLastTouchedWidgetId = -1;

int iLastReleasedWidgetId = -1;

int (*CTouchInterface__IsReleased)(int iWidgetId, int iUnk, int iEnableWidget);
int CTouchInterface__IsReleased_hook(int iWidgetId, int iUnk, int iEnableWidget)
{
	uintptr_t dwRetAddr = 0;
	__asm__ volatile ("mov %0, lr" : "=r" (dwRetAddr));
	dwRetAddr -= g_libGTASA;

	int iReleased = CTouchInterface__IsReleased(iWidgetId, iUnk, iEnableWidget);
	if(iReleased && iEnableWidget)
	{
		iLastReleasedWidgetId = iWidgetId;
	}

	return iReleased;
}

int (*CTextureDatabaseRuntime__GetEntry)(uintptr_t thiz, const char* a2, bool* a3);
int CTextureDatabaseRuntime__GetEntry_hook(uintptr_t thiz, const char* a2, bool* a3)
{
	if (!thiz)
	{
		return -1;
	}
	return CTextureDatabaseRuntime__GetEntry(thiz, a2, a3);
}

uintptr_t (*CTxdStore__TxdStoreFindCB)(const char * name);

uintptr_t CTxdStore__TxdStoreFindCB_hook(const char* name)
{
    if (!g_libGTASA || !name || !name[0])
        return 0;

    // Funções originais da build arm64 2.10.
    using GetDatabaseFn = uintptr_t (*)(const char*);
    using RegisterFn = void (*)(uintptr_t);
    using GetTextureFn = uintptr_t (*)(const char*);
    using UnregisterFn = void (*)(uintptr_t);
    using GetCurrentTxdFn = int32_t (*)();
    using FindNamedTextureFn = uintptr_t (*)(int32_t, const char*);
    using GetTxdParentFn = int32_t (*)(int32_t);

    auto GetDatabase = reinterpret_cast<GetDatabaseFn>(
        g_libGTASA + 0x1EAC8C + 1);

    auto Register = reinterpret_cast<RegisterFn>(
        g_libGTASA + 0x1E9BC8 + 1);

    auto GetTexture = reinterpret_cast<GetTextureFn>(
        g_libGTASA + 0x1E9C64 + 1);

    auto Unregister = reinterpret_cast<UnregisterFn>(
        g_libGTASA + 0x1E9C80 + 1);

    auto GetCurrentTxd = reinterpret_cast<GetCurrentTxdFn>(
        g_libGTASA + 0x1DBA64 + 1);

    auto FindNamedTexture = reinterpret_cast<FindNamedTextureFn>(
        g_libGTASA + 0x1DB9B0 + 1);

    auto GetTxdParent = reinterpret_cast<GetTxdParentFn>(
        g_libGTASA + 0x5D428C + 1);

    // Mantém a ordem de busca utilizada pelo projeto.
    static const char* const databases[] = {
        "samp",
        "gta_int",
        "gta3"
    };

    // Estrutura nativa: numAlloced (4), numEntries (4), dataPtr.
    // Em arm64, dataPtr e cada elemento da lista ocupam 8 bytes.
    const uintptr_t registeredArray = g_libGTASA + 0x6BD174;

    const uint32_t count =
        *reinterpret_cast<const uint32_t*>(registeredArray + 4);

    const uintptr_t entries =
        *reinterpret_cast<const uintptr_t*>(registeredArray + 8);

    // Não percorre uma lista incoerente ou sem armazenamento.
    const bool validList = count <= 4096 && (count == 0 || entries != 0);

    for (const char* dbName : databases)
    {
        uintptr_t db = GetDatabase(dbName);

        // Um banco ausente não pode ser registrado nem consultado.
        if (!db)
        {
            FLog("[TEXFIX] banco '%s' não carregado; ignorando a busca nele",
                 dbName);
            continue;
        }

        bool alreadyRegistered = false;

        if (validList && entries)
        {
            const auto* registered =
                reinterpret_cast<const uintptr_t*>(entries);

            for (uint32_t i = 0; i < count; ++i)
            {
                if (registered[i] == db)
                {
                    alreadyRegistered = true;
                    break;
                }
            }
        }

        // Só desfazemos o registro quando fomos nós que o adicionamos.
        if (!alreadyRegistered)
            Register(db);

        uintptr_t texture = GetTexture(name);

        if (!alreadyRegistered)
            Unregister(db);

        if (texture)
            return texture;
    }

    // Fallback original: procurar no TXD atual e nos seus pais.
    int32_t current = GetCurrentTxd();

    // Protege contra ciclos acidentais na cadeia de TXDs.
    for (int depth = 0; current && depth < 128; ++depth)
    {
        uintptr_t texture = FindNamedTexture(current, name);

        if (texture)
            return texture;

        int32_t parent = GetTxdParent(current);

        if (parent == current)
            break;

        current = parent;
    }

    return 0;
}



int (*CCustomRoadsignMgr_RenderRoadsignAtomic)(uintptr_t a1, uintptr_t a2);
int CCustomRoadsignMgr_RenderRoadsignAtomic_hook(uintptr_t a1, uintptr_t a2)
{
	if ( a1 )
		return CCustomRoadsignMgr_RenderRoadsignAtomic(a1, a2);
	return 0;
}

int (*_RwTextureDestroy)(uintptr_t a1);
int _RwTextureDestroy_hook(uintptr_t a1)
{
	int result; // r0

	if ( (uintptr_t)(a1 + 1) >= 2 )
		result = _RwTextureDestroy(a1);
	else
		result = 0;
	return result;
}

int (*CPed_UpdatePosition)(CPedGTA* a1);
int CPed_UpdatePosition_hook(CPedGTA* a1)
{
	int result = 0; // r0

	if ( GamePool_FindPlayerPed() == a1 )
		result = CPed_UpdatePosition(a1);
	return result;
}

void (*CCamera__Process)(uintptr_t thiz);
void CCamera__Process_hook(uintptr_t thiz)
{
	//if(pGame->GetCamera())
		//pGame->GetCamera()->Update();

	SleekMove::CameraProcess(CCamera__Process, thiz);   // tremor reescrito + tremor ocioso + FOV dinamico (game/sleek.cpp); chama o original
}

extern CJavaWrapper* pJavaWrapper;
void (*MainMenuScreen__OnExit)();
void MainMenuScreen__OnExit_hook()
{
	pGame->bIsGameExiting = true;

	pNetGame->GetRakClient()->Disconnect(0);

	pJavaWrapper->exitGame();
}

void (*rqVertexBufferSelect)(unsigned int **result);
void rqVertexBufferSelect_hook(unsigned int **result)
{
	uint32_t buffer = *(uint32_t *)*result;
	*result += 4;
	if ( buffer )
	{
		glBindBuffer(34962, *(uint32_t *)(buffer + 8));
		*(uint32_t*)(g_libGTASA + 0x6B8AF0) = 0;
	}
	else
	{
		glBindBuffer(34962, 0);
	}
}

// HandleTextureEnhancements(RwRaster*)
void (*HandleTextureEnhancements_original)(RwRaster*) = nullptr;

void HandleTextureEnhancements_hook(RwRaster* raster)
{
    // Ignora raster nulo sem gerar log repetitivo.
    if (raster == nullptr)
        return;

    HandleTextureEnhancements_original(raster);
}

uintptr_t* (*rpMaterialListDeinitialize)(RpMaterialList* matList);
uintptr_t* rpMaterialListDeinitialize_hook(RpMaterialList* matList)
{
	if(!matList || !matList->materials)
		return nullptr;

	return rpMaterialListDeinitialize(matList);
}

void (*rqVertexBufferDelete)(unsigned int **result);
void rqVertexBufferDelete_hook(unsigned int **result)
{
	uint32_t* buffer = *(uint32_t **)*result;
	*result += 4;
	glDeleteBuffers(1, reinterpret_cast<const GLuint *>(buffer + 2));
	buffer[2] = 0;
	if ( buffer )
		(*(void (**)(uint32_t *))(*buffer + 4))(buffer);
}

void rotate_ped_if_local(unsigned int *a1, unsigned int *a2)
{
	if ( GamePool_FindPlayerPed() == (CPedGTA*)a2 )
		*(uint32_t *)(a2 + 0x560) = *a1;
}

void (*player_control_zelda)(unsigned int *a2, unsigned int *a3);
void player_control_zelda_hook(unsigned int *a2, unsigned int *a3)
{
	rotate_ped_if_local(a2, a3);
}

// 006778B0
int (*rxOpenGLDefaultAllInOneRenderCB)(RwResEntry* resEntry, uintptr_t object, uint8_t type, uint32_t flags);
int rxOpenGLDefaultAllInOneRenderCB_hook(RwResEntry* resEntry, uintptr_t object, uint8_t type, uint32_t flags)
{
	if(!resEntry || !flags)
		return 0;

	return rxOpenGLDefaultAllInOneRenderCB(resEntry, object, type, flags);
}

// 00677CB4
int (*CCustomBuildingDNPipeline__CustomPipeRenderCB)(RwResEntry* resEntry, uintptr_t object, uint8_t type, uint32_t flags);
int CCustomBuildingDNPipeline__CustomPipeRenderCB_hook(RwResEntry* resEntry, uintptr_t object, uint8_t type, uint32_t flags)
{
    if(!resEntry || !flags)
        return 0;

	return CCustomBuildingDNPipeline__CustomPipeRenderCB(resEntry, object, type, flags);
}

int (*EmuShader_Select)(uintptr_t *result);
int EmuShader_Select_hook(uintptr_t *result)
{
	int result1;
	if ( *result >= 0x1000 )
		return EmuShader_Select(result);
	return 0;
}

float float_4DD9E8;
float ms_fTimeStep;
float fMagic = 50.0f / 30.0f;
void (*CTaskSimpleUseGun__SetMoveAnim)(uintptr_t *thiz, uintptr_t *a2);
void CTaskSimpleUseGun__SetMoveAnim_hook(uintptr_t *thiz, uintptr_t *a2)
{
	ms_fTimeStep = *(float*)(g_libGTASA + 0x96B500);
	float_4DD9E8 = *(float*)(g_libGTASA + 0x4DD9E8);
	float_4DD9E8 = (fMagic) * (0.1f / ms_fTimeStep);
	CTaskSimpleUseGun__SetMoveAnim(thiz, a2);
}

int (*CAnimManager_UncompressAnimation)(uintptr_t result);
int CAnimManager_UncompressAnimation_hook(uintptr_t result)
{
	if ( result )
		return CAnimManager_UncompressAnimation(result);
	return 0;
}

void readVehiclesAudioSettings();

void (*CVehicleModelInfo__SetupCommonData)();

void CVehicleModelInfo__SetupCommonData_hook() {
	CVehicleModelInfo__SetupCommonData();
	readVehiclesAudioSettings();
}

extern VehicleAudioPropertiesStruct VehicleAudioProperties[20000];
static uintptr_t addr_veh_audio = (uintptr_t) &VehicleAudioProperties[0];

void (*CAEVehicleAudioEntity__GetVehicleAudioSettings)(uintptr_t thiz, int16_t a2, int a3);

void CAEVehicleAudioEntity__GetVehicleAudioSettings_hook(uintptr_t dest, int16_t a2, int ID) {
	int iAudioIdx = ID - 400;
	if (iAudioIdx < 0 || iAudioIdx >= 20000) iAudioIdx = 0; // ID customizado/invalido: usa o 1o perfil de audio
	memcpy((void *) dest, &VehicleAudioProperties[iAudioIdx], sizeof(VehicleAudioPropertiesStruct));
}

void (*CRadar_ClearBlip)(uint32_t a2);
void CRadar_ClearBlip_hook(uint32_t a2)
{
	uintptr_t dwRetAddr = 0;
	GET_LR(dwRetAddr);

	//LOGI("[CRadar::ClearBlip]: %d called from 0x%X", (uint16_t)a2, dwRetAddr);

	if ( (uint16_t)a2 > 249 )
	{
		LOGI("[CRadar::ClearBlip]: Invalid blip ID (%d) called from 0x%X", (uint16_t)a2, dwRetAddr);
	}
	else
	{
		CRadar_ClearBlip(a2);
	}
}

/* =============================================================================== */

void InstallHuaweiCrashFixHooks()
{
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x677498, (uintptr_t)rqVertexBufferSelect_hook, (uintptr_t*)&rqVertexBufferSelect);
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x679B14, (uintptr_t)rqVertexBufferDelete_hook, (uintptr_t*)&rqVertexBufferDelete);
	//CHook::InstallPLT(g_libGTASA + 0x677B6C, (uintptr_t)rqSetAlphaTest_hook, (uintptr_t*)&rqSetAlphaTest);
}

/* =============================================================================== */
// sortLODs (libGTASA 0x4f5104, comparador do qsort de CRenderer::RenderEverythingBarRoads).
// O original le  entidade->rwObject -> atomic -> geometria(+0x30) -> dados(+0x98) -> ArrayState*(+0x5c)  e chama
// emu_ArraysGetID(ArrayState*) (= [ArrayState+0x30]) SEM testar o ArrayState. Esse ponteiro so existe depois que a geometria foi
// desenhada/instanciada pela 1a vez; um LOD (ou qualquer "big building") recem-carregado ainda nao tem => SIGSEGV 'Fault address 0x30'
// (libGTASA+0x250610). Aqui o mesmo calculo com todos os ponteiros checados (chave 0 enquanto nao existir). Mesma ordem: id decrescente.
static uint64_t SortLODKey(void* ent)
{
	if (!ent) return 0;
	uint8_t* rw = *(uint8_t**)((uint8_t*)ent + 0x20);
	if (!rw) return 0;
	RpAtomic* at = (rw[0] == 1) ? (RpAtomic*)rw : GetFirstAtomic((RpClump*)rw);
	if (!at) return 0;
	uint8_t* geom = *(uint8_t**)((uint8_t*)at + 0x30);
	if (!geom) return 0;
	uint8_t* dat = *(uint8_t**)(geom + 0x98);
	if (!dat) return 0;
	uint64_t st = 0; memcpy(&st, dat + 0x5c, sizeof(st));
	if (!st) return 0;
	return *(uint64_t*)(st + 0x30);
}
int (*sortLODs_orig)(const void*, const void*) = nullptr;
int sortLODs_hook(const void* a, const void* b)
{
	static bool s_said = false; if (!s_said) { s_said = true; FLog("[CRASHFIX] sortLODs: hook em uso"); }
	const uint64_t ka = SortLODKey(*(void* const*)a), kb = SortLODKey(*(void* const*)b);
	return ka < kb ? 1 : (ka > kb ? -1 : 0);
}

// InstallCrashFixHooks() fica dentro de InstallSAMPHooks(), que NAO e chamada em lugar nenhum: o hook tem de sair de InstallHooks().
void InstallSortLodsFix()
{
	static bool done = false; if (done) return; done = true;
	// sortLODs: endereco fixo da libGTASA deste projeto (_Z8sortLODsPKvS0_ = +0x4f5104); o resultado vai para o log
	void* h = shadowhook_hook_func_addr((void*)(g_libGTASA + 0x4f5104), (void*)&sortLODs_hook, (void**)&sortLODs_orig);
	FLog("[CRASHFIX] sortLODs (LOD sem ArrayState): hook %s", h ? "OK" : "ERRO (o crash em emu_ArraysGetID continua)");
}

/* =============================================================================== */
// SetHierarchyForSkinAtomic (libGTASA 0x45ba4c, callback de RpClumpForAllAtomics em CClumpModelInfo::CreateInstance).
// Original: com 'data' (a hierarquia HAnim do clone) liga a hierarquia ao PRIMEIRO atomic e devolve NULL, o que PARA a iteracao:
// um skin.dff com 2+ atomics skinned (corpo + geometria extra dos cabelos, ver DffSplit) deixava os demais SEM hierarquia e o jogo
// nao os desenhava (cabelo novo invisivel). Aqui: liga a mesma hierarquia a TODO atomic com skin e continua. Sem 'data' (SetClump,
// que ja percorre todos pelo frame) chama o original. Clump com 1 atomic: comportamento identico ao original.
static RpAtomic* (*SetHierarchyForSkinAtomic_orig)(RpAtomic*, void*) = nullptr;
static RpAtomic* SetHierarchyForSkinAtomic_hook(RpAtomic* atomic, void* data)
{
	if (!data) return SetHierarchyForSkinAtomic_orig ? SetHierarchyForSkinAtomic_orig(atomic, data) : atomic;
	if (atomic && RpAtomicGetGeometry(atomic) && RpSkinGeometryGetSkin(RpAtomicGetGeometry(atomic)))
		RpSkinAtomicSetHAnimHierarchy(atomic, (RpHAnimHierarchy*)data);
	return atomic;     // continua: o original devolvia NULL (parava no 1o atomic)
}
void InstallSkinHierarchyFix()
{
	static bool done = false; if (done) return; done = true;
	void* h = shadowhook_hook_func_addr((void*)(g_libGTASA + 0x45ba4c), (void*)&SetHierarchyForSkinAtomic_hook, (void**)&SetHierarchyForSkinAtomic_orig);
	FLog("[CRASHFIX] SetHierarchyForSkinAtomic (hierarquia em todos os atomics skinned): hook %s", h ? "OK" : "ERRO (cabelo da 2a geometria continua invisivel)");
}

void InstallCrashFixHooks()
{
	// some crashfixes
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x66F5AC, (uintptr_t)CCustomRoadsignMgr_RenderRoadsignAtomic_hook, (uintptr_t*)&CCustomRoadsignMgr_RenderRoadsignAtomic);
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x67332C, (uintptr_t)_RwTextureDestroy_hook, (uintptr_t*)&_RwTextureDestroy);
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x671458, (uintptr_t)CPed_UpdatePosition_hook, (uintptr_t*)&CPed_UpdatePosition);
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x675490, (uintptr_t)RwFrameAddChild_hook, (uintptr_t*)&RwFrameAddChild);
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x672D14, (uintptr_t)CTextureDatabaseRuntime__GetEntry_hook, (uintptr_t*)&CTextureDatabaseRuntime__GetEntry);
	//CHook::InstallPLT(g_libGTASA + 0x66FBD0, (uintptr_t)RpClumpForAllAtomics_hook, (uintptr_t*)&RpClumpForAllAtomics);
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x6730F0, (uintptr_t)rpMaterialListDeinitialize_hook, (uintptr_t*)&rpMaterialListDeinitialize);
	//CHook::InstallPLT(g_libGTASA + 0x6778B0, (uintptr_t)rxOpenGLDefaultAllInOneRenderCB_hook, (uintptr_t*)&rxOpenGLDefaultAllInOneRenderCB);
	//CHook::InstallPLT(g_libGTASA + 0x677CB4, (uintptr_t)CCustomBuildingDNPipeline__CustomPipeRenderCB_hook, (uintptr_t*)&CCustomBuildingDNPipeline__CustomPipeRenderCB);
	//CHook::InstallPLT(g_libGTASA + 0x66F9E8, (uintptr_t)EmuShader_Select_hook, (uintptr_t*)&EmuShader_Select);
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x6750D4, (uintptr_t)CAnimManager_UncompressAnimation_hook, (uintptr_t*)&CAnimManager_UncompressAnimation);
	//CHook::InstallPLT(g_libGTASA + 0x670E1C, (uintptr_t)CStreaming__MakeSpaceFor_hook, (uintptr_t*)&CStreaming__MakeSpaceFor);
}

void InstallWeaponFireHooks()
{
	//CHook::InstallPLT(g_libGTASA + 0x6716D0, (uintptr_t)CWeapon_FireInstantHit_hook, (uintptr_t*)&CWeapon_FireInstantHit);
	//CHook::InstallPLT(g_libGTASA + 0x671F10, (uintptr_t)CWorld_ProcessLineOfSight_hook, (uintptr_t*)&CWorld_ProcessLineOfSight);
	//CHook::InstallPLT(g_libGTASA + 0x670A10, (uintptr_t)CWeapon_FireSniper_hook, (uintptr_t*)&CWeapon_FireSniper);
	//CHook::InstallPLT(g_libGTASA + 0x66EAC4, (uintptr_t)CBulletInfo_AddBullet_hook, (uintptr_t*)&CBulletInfo_AddBullet);
}

void InstallSAMPHooks()
{
	//CHook::InstallPLT(g_libGTASA + 0x677EA0, (uintptr_t)MainMenuScreen__OnExit_hook, (uintptr_t*)&MainMenuScreen__OnExit);
	// samp main loop
	//CHook::InstallPLT(g_libGTASA + 0x67589C, (uintptr_t)Render2dStuff_hook, (uintptr_t*)&Render2dStuff);
	// imgui
	//CHook::InstallPLT(g_libGTASA + 0x6710C4, (uintptr_t)Idle_hook, (uintptr_t*)&Idle);
	//CHook::InstallPLT(g_libGTASA + 0x675DE4, (uintptr_t)AND_TouchEvent_hook, (uintptr_t*)&AND_TouchEvent);
	// splashscreen
	//ARMHook::installHook(g_libGTASA + 0x43AF28, (uintptr_t)DisplayScreen_hook, (uintptr_t*)&DisplayScreen);
	// gangzones
	//CHook::InstallPLT(g_libGTASA + 0x67196C, (uintptr_t)CRadar_DrawRadarGangOverlay_hook, (uintptr_t*)&CRadar_DrawRadarGangOverlay);
	// radar
	//CHook::InstallPLT(g_libGTASA+0x675914, (uintptr_t)CRadar__SetCoordBlip_hook, (uintptr_t*)&CRadar__SetCoordBlip);
	// removebuilding
	//CHook::InstallPLT(g_libGTASA + 0x675E6C, (uintptr_t)CFileLoader__LoadObjectInstance_hook, (uintptr_t*)&CFileLoader__LoadObjectInstance);
	// obj material
	//ARMHook::installHook(g_libGTASA + 0x454EF0, (uintptr_t)CObject_Render_hook, (uintptr_t*)& CObject_Render);
	// textdraw models
	//CHook::InstallPLT(g_libGTASA + 0x66FE58, (uintptr_t)CGame_Process_hook, (uintptr_t*)& CGame_Process);
	// enter vehicle as driver
	//ARMHook::codeInject(g_libGTASA + 0x40AC28, (uintptr_t)TaskEnterVehicle_hook, 0);
    //CHook::InstallPLT(g_libGTASA+0x6733F0, (uintptr_t)TaskEnterVehicle_hook, (uintptr_t*)&TaskEnterVehicle);
	// radar color
	//CHook::InstallPLT(g_libGTASA + 0x673950, (uintptr_t)CHudColours__GetIntColour_hook, (uintptr_t*)& CHudColours__GetIntColour);
	// exit vehicle
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x671984, (uintptr_t)CTaskComplexLeaveCar_hook, (uintptr_t*)& CTaskComplexLeaveCar);
    // [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x675320, (uintptr_t)CTaskComplexLeaveCar_hook, (uintptr_t*)& CTaskComplexLeaveCar);
    // attach obj to ped
	//CHook::InstallPLT(g_libGTASA + 0x675C68, (uintptr_t)CWorld_ProcessPedsAfterPreRender_Hook, (uintptr_t*)&CWorld_ProcessPedsAfterPreRender);
	// game pause
	//CHook::InstallPLT(g_libGTASA + 0x672644, (uintptr_t)CTimer_StartUserPause_hook, (uintptr_t*)&CTimer_StartUserPause);
	//CHook::InstallPLT(g_libGTASA + 0x67056C, (uintptr_t)CTimer_EndUserPause_hook, (uintptr_t*)&CTimer_EndUserPause);
	// aim
	// Crosshair Fix
	//ms_fAspectRatio = (float*)(g_libGTASA+0xCC7F00);
	//CHook::InstallPLT(g_libGTASA + 0x672880, (uintptr_t)DrawCrosshair_hook, (uintptr_t*)&DrawCrosshair);

	// fix radar in passenger
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA+0x671BBC, (uintptr_t)FindPlayerSpeed_hook, (uintptr_t*)&FindPlayerSpeed);

	// fix texture loading
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x676034, (uintptr_t)CTxdStore__TxdStoreFindCB_hook, (uintptr_t*)&CTxdStore__TxdStoreFindCB);

	// interpolate camera fix
	// CCamera::Process agora e hookeada em SleekMove::InstallCameraHook (inline, pelo simbolo). O PLT 0x6717BC era offset de 32 bits e escrevia em .rodata no ARM64.

	// for surfing
	//CHook::InstallPLT(g_libGTASA + 0x66EAE8, (uintptr_t)CWorld_ProcessAttachedEntities_Hook, (uintptr_t*)&CWorld_ProcessAttachedEntities);

	//CHook::InstallPLT(g_libGTASA + 0x67193C, (uintptr_t)player_control_zelda_hook, (uintptr_t*)&player_control_zelda);

	//ARMHook::installHook(g_libGTASA + 0x4DD5E8, (uintptr_t)CTaskSimpleUseGun__SetMoveAnim_hook, (uintptr_t*)&CTaskSimpleUseGun__SetMoveAnim);

    // hueta ne rabotaet no pust budet (tipo ne kak v 1.08)
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x674280, (uintptr_t) CVehicleModelInfo__SetupCommonData_hook, (uintptr_t*)&CVehicleModelInfo__SetupCommonData);
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x06D008, (uintptr_t) CAEVehicleAudioEntity__GetVehicleAudioSettings_hook, (uintptr_t*)&CAEVehicleAudioEntity__GetVehicleAudioSettings);

	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x66FF0C, (uintptr_t)CRadar_ClearBlip_hook, (uintptr_t*)&CRadar_ClearBlip);

	// skills
	// [ARM64] offset de 32 bits (nao e slot de GOT no libGTASA ARM64) - desativado: CHook::InstallPLT(g_libGTASA + 0x6749D0, (uintptr_t)CPed__GetWeaponSkill_hook, (uintptr_t*)&CPed__GetWeaponSkill);

    //InstallHuaweiCrashFixHooks();
	InstallCrashFixHooks();
	InstallWeaponFireHooks();
	HookCPad();
}

void ReadSettingFile();
void ApplyFPSPatch(uint8_t fps);
void (*NvUtilInit)();
void NvUtilInit_hook()
{
    FLog("NvUtilInit");

    NvUtilInit();

    g_pszStorage = (char*)(g_libGTASA + 0x8B46A8); // StorageRootBuffer

    ReadSettingFile();

    ApplyFPSPatch(120);
}

struct stFile
{
    int isFileExist;
    FILE *f;
};

char lastFile[123];

stFile* NvFOpen(const char* r0, const char* r1, int r2, int r3)
{
    strcpy(lastFile, r1);

    static char path[255]{};
    memset(path, 0, sizeof(path));

    sprintf(path, "%s%s", g_pszStorage, r1);

    // ----------------------------
    if(!strncmp(r1+12, "mainV1.scm", 10))
    {
        sprintf(path, "%sSAMP/main.scm", g_pszStorage);
        FLog("Loading %s", path);
    }
    // ----------------------------
    if(!strncmp(r1+12, "SCRIPTV1.IMG", 12))
    {
        sprintf(path, "%sSAMP/script.img", g_pszStorage);
        FLog("Loading script.img..");
    }
    // ----------------------------
    if(!strncmp(r1, "DATA/PEDS.IDE", 13))
    {
        sprintf(path, "%sSAMP/peds.ide", g_pszStorage);
        FLog("Loading peds.ide..");
    }
    // ----------------------------
    if(!strncmp(r1, "DATA/VEHICLES.IDE", 17))
    {
        sprintf(path, "%sSAMP/vehicles.ide", g_pszStorage);
        FLog("Loading vehicles.ide..");
    }

    if (!strncmp(r1, "DATA/GTA.DAT", 12))
    {
        sprintf(path, "%sSAMP/gta.dat", g_pszStorage);
        FLog("Loading gta.dat..");
    }

    if (!strncmp(r1, "DATA/HANDLING.CFG", 17))
    {
        sprintf(path, "%sSAMP/handling.cfg", g_pszStorage);
        FLog("Loading handling.cfg..");
    }

    if (!strncmp(r1, "DATA/WEAPON.DAT", 15))
    {
        sprintf(path, "%sSAMP/weapon.dat", g_pszStorage);
        FLog("Loading weapon.dat..");
    }

    if (!strncmp(r1, "DATA/FONTS.DAT", 15))
    {
        sprintf(path, "%sdata/fonts.dat", g_pszStorage);
        FLog("Loading weapon.dat..");
    }

    if (!strncmp(r1, "DATA/PEDSTATS.DAT", 15))
    {
        sprintf(path, "%sdata/pedstats.dat", g_pszStorage);
        FLog("Loading weapon.dat..");
    }

    if (!strncmp(r1, "DATA/TIMECYC.DAT", 15))
    {
        sprintf(path, "%sdata/timecyc.dat", g_pszStorage);
        FLog("Loading weapon.dat..");
    }

    if (!strncmp(r1, "DATA/POPCYCLE.DAT", 15))
    {
        sprintf(path, "%sdata/popcycle.dat", g_pszStorage);
        FLog("Loading weapon.dat..");
    }

    auto *st = (stFile*)malloc(0x10);

    st->isFileExist = false;

    FILE *f  = fopen(path, "rb");

    if(f)
    {
        st->isFileExist = true;
        st->f = f;
        return st;
    }
    else
    {
//        FLog("NVFOpen hook | Error: file not found (%s)", path);
        free(st);
        return nullptr;
    }
}

bool g_bPlaySAMP = false;

void MainMenu_OnStartSAMP()
{
    if(g_bPlaySAMP) return;

    //InitInMenu();
    pGame->StartGame();

    // StartGameScreen::OnNewGameCheck()
    (( void (*)())(g_libGTASA + 0x365EA0))();

    g_bPlaySAMP = true;
}

unsigned int (*MainMenuScreen__Update)(uintptr_t thiz, float a2);
unsigned int MainMenuScreen__Update_hook(uintptr_t thiz, float a2)
{
    unsigned int ret = MainMenuScreen__Update(thiz, a2);
    MainMenu_OnStartSAMP();
    return ret;
}

void (*StartGameScreen__OnNewGameCheck)();
void StartGameScreen__OnNewGameCheck_hook()
{
    // отключить кнопку начать игру
    if(g_bPlaySAMP)
        return;

    StartGameScreen__OnNewGameCheck();
}

void (*CTaskSimpleUseGun__RemoveStanceAnims)(uintptr* thiz, void* ped, float a3);
void CTaskSimpleUseGun__RemoveStanceAnims_hook(uintptr* thiz, void* ped, float a3)
{
    if(!thiz)
        return;

    uintptr* m_pAnim = (uintptr*)(thiz + 0x2c);
    if(m_pAnim) {
        if (!((uintptr *)(m_pAnim + 0x14)))
            return;
    }
    CTaskSimpleUseGun__RemoveStanceAnims(thiz, ped, a3);
}

int (*CCollision__ProcessVerticalLine)(float *a1, float *a2, uintptr_t a3, uintptr_t a4, int *a5, int a6, int a7, uintptr_t a8);
int CCollision__ProcessVerticalLine_hook(float *a1, float *a2, uintptr_t a3, uintptr_t a4, int *a5, int a6, int a7, uintptr_t a8)
{
    int result; // r0

    if (a3)
        result = CCollision__ProcessVerticalLine(a1, a2, a3, a4, a5, a6, a7, a8);
    else
        result = 0;
    return result;
}

int(*CUpsideDownCarCheck__IsCarUpsideDown)(int, int);
int CUpsideDownCarCheck__IsCarUpsideDown_hook(int a1, int a2)
{
    /* Passengers leave the vehicle out of fear if it overturns */

//	if (*(uintptr_t*)(a2 + 20))
//	{
//		return CUpsideDownCarCheck__IsCarUpsideDown(a1, a2);
//	}
    return 0;
}

int (*CTaskSimpleGetUp__ProcessPed)(uintptr_t* thiz, CPedGTA* ped);
int CTaskSimpleGetUp__ProcessPed_hook(uintptr_t* thiz, CPedGTA* ped)
{
    //return false;
    if(!ped)return 0;
    int res = 0;
    try {
        res = CTaskSimpleGetUp__ProcessPed(thiz, ped);
    }
    catch(...) {
        return 0;
    }

    return res;
}

int64 getmip()
{
    return 1;
}

uint64_t* RQCommand_rqSetAlphaTest(uint64_t *result)
{
    *result += 8;
    return result;
}

int64 GetInputType(void)
{
    return 0LL;
}

int (*CAnimBlendNode__FindKeyFrame)(int64_t, float, int, int);
int CAnimBlendNode__FindKeyFrame_hook(int64_t a1, float a2, int a3, int a4)
{
    if (*(uintptr_t*)(a1 + 16))
    {
        return CAnimBlendNode__FindKeyFrame(a1, a2, a3, a4);
    }
    else return 0;
}

RwFrame* CClumpModelInfo_GetFrameFromId_Post(RwFrame* pFrameResult, RpClump* pClump, int id)
{
    if (pFrameResult)
        return pFrameResult;

    uintptr_t calledFrom = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
    calledFrom -= g_libGTASA;

    if (calledFrom == 0x00515708                // CVehicle::SetWindowOpenFlag
        || calledFrom == 0x00515730             // CVehicle::ClearWindowOpenFlag
        || calledFrom == 0x00338698             // CVehicleModelInfo::GetOriginalCompPosition
        || calledFrom == 0x00338B2C)            // CVehicleModelInfo::CreateInstance
    {
        return nullptr;
    }

    for (uint32_t i = 2; i < 40; i++)
    {
        uint32_t uiNewId = id + (i / 2) * ((i & 1) ? -1 : 1);
        RwFrame* pNewFrameResult = ((RwFrame* (*)(RpClump*, int))(g_libGTASA + 0x0045BE40))(pClump, uiNewId);

        if (pNewFrameResult)
        {
            return pNewFrameResult;
        }
    }

    return nullptr;
}

RwFrame* (*CClumpModelInfo_GetFrameFromId)(RpClump*, int);
RwFrame* CClumpModelInfo_GetFrameFromId_hook(RpClump* a1, int a2)
{
    return CClumpModelInfo_GetFrameFromId_Post(CClumpModelInfo_GetFrameFromId(a1, a2), a1, a2);
}

void (*FxEmitterBP_c__Render)(uintptr_t* a1, int a2, int a3, float a4, char a5);
void FxEmitterBP_c__Render_hook(uintptr_t* a1, int a2, int a3, float a4, char a5)
{
    if(!a1 || !a2) return;
    uintptr_t* temp = *((uintptr_t**)a1 + 3);
    if (!temp)
    {
        return;
    }
    FxEmitterBP_c__Render(a1, a2, a3, a4, a5);
}

bool (*RwResourcesFreeResEntry)(void* entry);
bool RwResourcesFreeResEntry_hook(void* entry)
{
    bool result;
    if (entry) result = RwResourcesFreeResEntry(entry);
    else result = false;
    return result;
}

static uint32_t dwRLEDecompressSourceSize = 0;

size_t (*OS_FileRead)(OSFile a1, void *buffer, size_t numBytes);
size_t OS_FileRead_hook(OSFile a1, void *buffer, size_t numBytes)
{
    dwRLEDecompressSourceSize = numBytes;

    return OS_FileRead(a1, buffer, numBytes);
}
void (*RLEDecompress)(
    uint8_t* pDest,
    size_t uiDestSize,
    const uint8_t* pSrc,
    size_t uiSegSize,
    uint32_t uiEscape
) = nullptr;


void RLEDecompress_hook(
    uint8_t* pDest,
    size_t uiDestSize,
    const uint8_t* pSrc,
    size_t uiSegSize,
    uint32_t uiEscape)
{
    uintptr_t lr = 0;

    asm volatile(
        "mov %0, x30"
        : "=r"(lr)
    );

    static int count = 0;
    const int n = ++count;

    /*
     * Validação básica.
     */
    if (!pDest ||
        !pSrc ||
        uiDestSize == 0 ||
        uiSegSize == 0)
    {
        if (n <= 30)
        {
            FLog(
                "[RLED INVALID] #%d "
                "dest=%p src=%p destSize=%zu segSize=%zu escape=0x%X",
                n,
                pDest,
                pSrc,
                uiDestSize,
                uiSegSize,
                uiEscape
            );
        }

        return;
    }


    /*
     * Se a função original existe, usamos a implementação original.
     *
     * Isso evita alterar o comportamento normal do GTA.
     */
    if (RLEDecompress)
    {
        RLEDecompress(
            pDest,
            uiDestSize,
            pSrc,
            uiSegSize,
            uiEscape
        );

        return;
    }


    /*
     * Fallback somente se a função original não estiver disponível.
     *
     * IMPORTANTE:
     * Não usamos mais dwRLEDecompressSourceSize
     * como limite de leitura.
     *
     * Sem conhecer o tamanho real do buffer de origem,
     * não é seguro inventar um pEndOfSrc.
     */
    if (n <= 30)
    {
        FLog(
            "[RLED WARNING] Original RLEDecompress=NULL "
            "caller=0x%lx offset=0x%lx",
            (unsigned long)lr,
            (unsigned long)(lr - g_libGTASA)
        );
    }

    return;
}
void (*CGame_Process)();
void CGame_Process_hook()
{
    if(pGame->bIsGameExiting)return;

    CGame_Process();

    if (pNetGame)
    {
        if(pGame && pGame->FindPlayerPed() && pUI && pUI->buttonpanel() && pUI->buttonpanel()->m_bH)
        {
            if(pGame->FindPlayerPed()->IsInVehicle())
            {
                pUI->buttonpanel()->m_bH->setCaption("D/B");
            }
            else
                pUI->buttonpanel()->m_bH->setCaption("H");
        }

        CObjectPool* pObjectPool = pNetGame->GetObjectPool();
        if (pObjectPool) {
            pObjectPool->Process();
            pObjectPool->ProcessMaterialText();
        }

        CTextDrawPool* pTextDrawPool = pNetGame->GetTextDrawPool();
        if (pTextDrawPool) {
            pTextDrawPool->SnapshotProcess();
        }
    }
}

// =====================================================================================
//  VITAL STATS (segurar o HUD do player) -> tela de roupas (/roupas)
// =====================================================================================
//  Menu nativo (STAMINA / MUSCLE / FAT / SEX APPEAL / RESPECT, com o dia "WED") esta
//  compilado dentro da libGTASA.so. Cadeia (arm64, este build):
//
//    CTouchInterface::IsHeldDown(0xA0)                 <- dedo segurado no HUD (player info)
//      -> CPad::GetDisplayVitalStats(CPed*)  0x4DF310  <- true enquanto segura, false ao soltar
//      -> CHud::Draw()  0x51F6F0 (chamada em 0x51F8B0) <- grava CHud::bDrawingVitalStats e
//                                                         liga o widget 0xB7 (CWidgetVitalStats)
//      -> CWidgetVitalStats::Draw()  0x389420          <- desenha o painel
//
//  Aqui o hook chama o original (mantem a logica nativa de "segurar": pausa, cutscene...) e:
//     false -> true  : abre a tela de roupas   (mesmo efeito de digitar  /roupas)
//     true  -> false : fecha a tela de roupas  (mesmo efeito de          /roupas fechar)
//  e SEMPRE devolve false ao jogo, entao o painel nativo nunca aparece.
//  /roupas e /roupas fechar sao comandos locais (chat.cpp): chamam estes mesmos metodos.
static bool (*CPad__GetDisplayVitalStats)(void* thiz, void* ped) = nullptr;
static bool g_vitalStatsClothesOpen = false;   // true = a tela foi aberta POR este hook
static int  g_vitalStatsMissedFrames = 0;      // frames seguidos sem o jogo perguntar

static void VitalStatsClothes_Set(bool open)
{
    if (g_vitalStatsClothesOpen == open)
        return;                                 // so age na MUDANCA (nada de JNI por frame)

    g_vitalStatsClothesOpen = open;

    if (!pJavaWrapper)
        return;

    if (open)
    {
        pJavaWrapper->ShowClothesUI();          // == /roupas
        FLog("[VITALSTATS->ROUPAS] segurou: abrindo ROUPAS.HTML");
    }
    else
    {
        pJavaWrapper->HideClothesUI();          // == /roupas fechar
        FLog("[VITALSTATS->ROUPAS] soltou: fechando ROUPAS.HTML");
        // Opcional: avisar o servidor, como o botao FECHAR do HTML faz.
        // if (pNetGame) pNetGame->SendChatCommand("/roupas_fechar");
    }
}

bool CPad__GetDisplayVitalStats_hook(void* thiz, void* ped)
{
    const bool held = CPad__GetDisplayVitalStats ? CPad__GetDisplayVitalStats(thiz, ped) : false;

    g_vitalStatsMissedFrames = 0;
    VitalStatsClothes_Set(held);

    return false;                               // desativa o menu nativo
}

// Trava de seguranca (chamada 1x por frame em ClothesFrameTick). CHud::Draw nao pergunta
// nada quando o menu de pausa esta aberto, em cutscene/widescreen, ao tirar foto etc.
// Se isso acontecer com a tela aberta, o "soltou" nunca chegaria: fecha apos 3 frames.
// Esconde o ICONE e a MUNICAO nativos de arma do HUD (CWidgetPlayerInfo, canto superior
// direito). So essas 2 funcoes de desenho: vida/colete/dinheiro/relogio continuam, e o
// "segurar o HUD" (abre /roupas) tambem. Ponha false para o HUD nativo voltar.
static const bool kHideNativeWeaponHud = true;

// Esconde a barra de VIDA e a de COLETE nativas (canto superior direito): a HUD do Maximo RP
// (gui/samp_widgets/hud.cpp) as substitui por circulos. A barra de FOLEGO (nadando) e as
// estrelas de procurado continuam nativas. Ponha false para as barras nativas voltarem.
static const bool kHideNativeHealthHud = true;

static void VitalStatsClothesWatchdog()
{
    if (!g_vitalStatsClothesOpen)
        return;

    if (++g_vitalStatsMissedFrames > 3)
        VitalStatsClothes_Set(false);
}

// Dedicated CGame::Process hook for clothes only. Do not enable the older
// CGame_Process_hook above: it also processes unrelated objects/textdraws.
// Always call the original first; only then drain a queued clothes request.
static bool g_ClothesFrameTickActive = false;   // vira true quando CGame::Process chama o tick
// Tick por frame (thread do jogo). Chamado por CGame::Process() (game.cpp), logo depois de
// ProcessMainThreadTasks(). Substitui o antigo hook PLT em g_libGTASA+0x66FE58, que apontava
// para dentro de CAutomobile::HydraulicControl() (.text; a GOT real de CGame::Process e 0x840198):
// o callback nunca era chamado e a escrita corrompia 8 bytes de codigo.
void ClothesFrameTick()
{
    g_ClothesFrameTickActive = true;

    if (pGame && pGame->bIsGameExiting)
        return;

    VitalStatsClothesWatchdog();           // fecha /roupas se o jogo parou de perguntar
    CCameraZoom::Process();                // aplica o zoom de camera salvo (pinca desativada)
    if (Diag::On("clothes")) CClothesSync::Process();               // CJ real (RPC do servidor e /cj)
    if (Diag::On("skin")) CCustomSkin::Process();                // skin DFF (/skin7)
    if (Diag::On("corptex")) CorpTex::Process();                    // texturas por corporacao, por jogador (/corp)
    ProcessPendingPlayerClothesRebuild();  // testes manuais (/testeclothes)
}

float (*CDraw__SetFOV)(float thiz, float a2);
float CDraw__SetFOV_hook(float thiz, float a2)
{
    float tmp = (float)((float)((float)(*(float *)&*(float *)(g_libGTASA + 0xCC7F00) - 1.3333) * 11.0) / 0.44444) + thiz;
    tmp += SleekMove::FovDelta();   // corrida/sprint/olhar para cima (game/sleek.cpp)
    if(tmp > 100) tmp = 100.0;
    *(float *)(g_libGTASA + 0x88E6BC) = tmp;
    return thiz;
}

void(*CStreaming__Init2)();
void CStreaming__Init2_hook()
{
    CStreaming__Init2();
    *(uint32_t*)(g_libGTASA+0x85EBD8) = 536870912;
}

int(*mpg123_param)(void* mh, int key, long val, int ZERO, double fval);
int mpg123_param_hook(void* mh, int key, long val, int ZERO, double fval)
{
    // 0x2000 = MPG123_SKIP_ID3V2
    // 0x200  = MPG123_FUZZY
    // 0x100  = MPG123_SEEKBUFFER
    // 0x40   = MPG123_GAPLESS
    return mpg123_param(mh, key, val | (0x2000 | 0x200 | 0x100 | 0x40), ZERO, fval);
}

#include "Widgets/TouchInterface.h"
void InjectHooks()
{
    FLog("InjectHooks");
    CHook::Write(g_libGTASA + 0x84F2D0, &Scene);

    CHook::RET("_ZN11CPopulation10InitialiseEv");

    CCustomCarEnvMapPipeline::InjectHooks();
    CCamera::InjectHooks(); //
    CReferences::InjectHooks(); //
    CModelInfo::injectHooks(); //
    CTimer::InjectHooks(); //
    //cTransmission::InjectHooks(); //
    CAnimBlendAssociation::InjectHooks(); //
    //cHandlingDataMgr::InjectHooks(); //
    CPools::InjectHooks(); //
    CVehicleGTA::InjectHooks(); //
    CMatrixLink::InjectHooks(); //
    CMatrixLinkList::InjectHooks(); //
    CStreaming::InjectHooks();
    CPlaceable::InjectHooks(); //
    CMatrix::InjectHooks(); //
    CCollision::InjectHooks(); //
    //CIdleCam::InjectHooks(); //
    CTouchInterface::InjectHooks(); //
    CWidgetGta::InjectHooks();
    CEntityGTA::InjectHooks(); //
    CPhysical::InjectHooks(); //
    CAnimManager::InjectHooks(); //
    //CCarEnterExit::InjectHooks();
    CPlayerPedGta::InjectHooks(); //
    CTaskManager::InjectHooks(); //
    //CPedIntelligence::InjectHooks(); //
    CWorld::InjectHooks(); //
    CGame::InjectHooks();
    ES2VertexBuffer::InjectHooks();
    CRQ_Commands::InjectHooks();
    CTxdStore::InjectHooks();
    CVisibilityPlugins::InjectHooks();
    //CAdjustableHUD::InjectHooks();

    // new
    //CClouds::InjectHooks();
    //CWeather::InjectHooks();
    //RenderBuffer::InjectHooks();
    CTimeCycle::InjectHooks();
    CCoronas::InjectHooks();
    //CDraw::InjectHooks();
    //CClock::InjectHooks();
    //CBirds::Init();
    CVehicleModelInfo::InjectHooks();
    //CPathFind::InjectHooks();
    CSprite2d::InjectHooks();
    //CFileLoader::InjectHooks();
    //CShadows::InjectHooks();
    CPickups::InjectHooks();
    CRenderer::InjectHooks();
    CStreamingInfo::InjectHooks();
    TextureDatabase::InjectHooks();
    TextureDatabaseEntry::InjectHooks();
    TextureDatabaseRuntime::InjectHooks();
    CCustomBuildingDNPipeline::InjectHooks();
    //CWidgetRadar::InjectHooks();

    //CRealTimeShadowManager::InjectHooks();
    CHook::Write(g_libGTASA+0xCE3EE8, &COcclusion::aOccluders);
    CHook::Write(g_libGTASA+0xCE8538, &COcclusion::NumOccludersOnMap);
}

// Ponteiro do botao de correr (CWidgetButtonSprint::Update, lido no assembly):
//     enchimento = clamp(1 - (m_fTimeCanRun + c) / (max + c), 0, 1)     com m_fTimeCanRun = playerData(+0x540)+0x24
//     max        = CStats::GetFatAndMuscleModifier(7)
// O ponteiro verde foi REMOVIDO a pedido: m_fTimeCanRun fica sempre no maximo (enchimento 0). A energia so aparece na HUD laranja.
void Hud_MirrorSprintPointer(void* ped, int pct)
{
    static float (*s_fatMuscle)(int) = (float(*)(int))dlsym(CHook::lib, "_ZN6CStats23GetFatAndMuscleModifierE17eStatModAbilities");
    if (!s_fatMuscle || !ped) return;
    const float mx = s_fatMuscle(7);
    uintptr_t pd = *(uintptr_t*)((uintptr_t)ped + 0x540);
    (void)pct;
    if (pd && mx > 0.0f) *(float*)(pd + 0x24) = mx;
}

// CPlayerPed::HandleSprintEnergy(bool, float) -> "pode correr". So moto/nado chamam (a pe nao chama; ver movemode.cpp).
// Stamina nativa desligada: sempre true; a energia e a da HUD.
static bool CPlayerPed__HandleSprintEnergy_hook(void* thiz, bool sprinting, float rate)
{
    return true;
}

void InstallSpecialHooks()
{
    InjectHooks();
    CHook::Redirect("_ZN5CGame20InitialiseRenderWareEv", &CGame::InitialiseRenderWare);
    CHook::InstallPLT(g_libGTASA + 0x84EC20, &StartGameScreen__OnNewGameCheck_hook, &StartGameScreen__OnNewGameCheck);

    CHook::InlineHook("_Z10NvUtilInitv", &NvUtilInit_hook, &NvUtilInit);

    CHook::RET("_ZN12CCutsceneMgr16LoadCutsceneDataEPKc"); // LoadCutsceneData
    CHook::RET("_ZN12CCutsceneMgr10InitialiseEv");			// CCutsceneMgr::Initialise

    CHook::Redirect("_Z7NvFOpenPKcS0_bb", &NvFOpen);

    CHook::InlineHook("_ZN14MainMenuScreen6UpdateEf", &MainMenuScreen__Update_hook, &MainMenuScreen__Update);

    CHook::RET("_ZN4CPed31RemoveWeaponWhenEnteringVehicleEi"); // CPed::RemoveWeaponWhenEnteringVehicle
    // Stamina NATIVA desligada (nao cansa, nunca bloqueia a corrida): a energia passa a ser a da HUD (game/stamina.h).
    CHook::Redirect("_ZN10CPlayerPed18HandleSprintEnergyEbf", &CPlayerPed__HandleSprintEnergy_hook);
    CHook::RET("_ZN8CClothes4InitEv");                                    // CClothes::Init
    CHook::RET("_ZN8CClothes13RebuildPlayerEP10CPlayerPedb");              // CClothes::RebuildPlayer
    CHook::RET("_ZNK35CPedGroupDefaultTaskAllocatorRandom20AllocateDefaultTasksEP9CPedGroupP4CPed"); // AllocateDefaultTasks

    CHook::InstallPLT(g_libGTASA + 0x840708, &RLEDecompress_hook, &RLEDecompress);

    CHook::InlineHook("_Z11OS_FileReadPvS_i", &OS_FileRead_hook, &OS_FileRead);

    CHook::InlineHook("_Z32_rxOpenGLDefaultAllInOneRenderCBP10RwResEntryPvhj", &rxOpenGLDefaultAllInOneRenderCB_hook, &rxOpenGLDefaultAllInOneRenderCB);
    CHook::InlineHook("_ZN25CCustomBuildingDNPipeline18CustomPipeRenderCBEP10RwResEntryPvhj", &CCustomBuildingDNPipeline__CustomPipeRenderCB_hook, &CCustomBuildingDNPipeline__CustomPipeRenderCB);
}
//////-------------------///---------------------//--------

static constexpr uintptr_t ADDR_CONSTRUCT_PED_MODEL = 0x541764;

void DebugRebuildStep4(CPlayerPedGta* player)
{
    FLog("[REBUILD DEBUG] ===== STEP 4 =====");

    if (!player)
    {
        FLog("[REBUILD DEBUG] player=NULL");
        return;
    }

    uintptr_t ped =
        reinterpret_cast<uintptr_t>(player);

    uintptr_t playerData =
        *reinterpret_cast<uintptr_t*>(ped + 0x540);

    if (!playerData)
    {
        FLog("[REBUILD DEBUG] playerData=NULL");
        return;
    }

    uintptr_t clothesDesc =
        *reinterpret_cast<uintptr_t*>(playerData + 0x08);

    if (!clothesDesc)
    {
        FLog("[REBUILD DEBUG] clothesDesc=NULL");
        return;
    }
FLog("[CLOTHES DESC] ===== DUMP =====");

for (int i = 0; i < 10; i++)
{
    uint32_t model =
        *reinterpret_cast<uint32_t*>(
            clothesDesc + (i * 4)
        );

    FLog(
        "[CLOTHES DESC] model[%d] = 0x%08X (%u)",
        i,
        model,
        model
    );
}

for (int i = 0; i < 18; i++)
{
    uint32_t texture =
        *reinterpret_cast<uint32_t*>(
            clothesDesc + 0x28 + (i * 4)
        );

    FLog(
        "[CLOTHES DESC] texture[%d] = 0x%08X (%u)",
        i,
        texture,
        texture
    );
}

FLog("[CLOTHES DESC] ===== FIM DUMP =====");
    int16_t modelId =
        *reinterpret_cast<int16_t*>(ped + 0x32);

    uintptr_t defaultClothes =
        g_libGTASA + 0xC3EBA0;

    using FnConstructPedModel =
        bool (*)(unsigned int,
                 void*,
                 void*,
                 bool);

    auto fn =
        reinterpret_cast<FnConstructPedModel>(
            g_libGTASA + ADDR_CONSTRUCT_PED_MODEL
        );

    FLog(
        "[REBUILD DEBUG] ConstructPedModel=%p",
        (void*)fn
    );

    FLog(
        "[REBUILD DEBUG] modelId=%d",
        static_cast<int>(modelId)
    );

    FLog(
        "[REBUILD DEBUG] clothesDesc=%p",
        (void*)clothesDesc
    );

    FLog(
        "[REBUILD DEBUG] defaultClothes=%p",
        (void*)defaultClothes
    );

    FLog(
        "[REBUILD DEBUG] chamando ConstructPedModel..."
    );

    // O endereco esta hookado em InstallHooks(), portanto esta chamada
    // passa pelo hook de ConstructPedModel e depois segue para o original.
    bool result =
        fn(
            static_cast<unsigned int>(
                static_cast<uint16_t>(modelId)
            ),
            reinterpret_cast<void*>(clothesDesc),
            reinterpret_cast<void*>(defaultClothes),
            false
        );

    FLog(
        "[REBUILD DEBUG] ConstructPedModel retornou=%d",
        result ? 1 : 0
    );

    FLog("[REBUILD DEBUG] ===== STEP 4 OK =====");
}

////////----------//////------/////-----/////----------/////
void DebugRebuildStep3(CPlayerPedGta* player)
{
    FLog("[REBUILD DEBUG] ===== STEP 3 =====");

    if (!player)
    {
        FLog("[REBUILD DEBUG] player=NULL");
        return;
    }

    uintptr_t ped = reinterpret_cast<uintptr_t>(player);

    uintptr_t playerData =
        *reinterpret_cast<uintptr_t*>(ped + 0x540);

    FLog(
        "[REBUILD DEBUG] ped=%p playerData=%p",
        (void*)ped,
        (void*)playerData
    );

    if (!playerData)
    {
        FLog("[REBUILD DEBUG] ERRO: playerData=NULL");
        return;
    }

    uintptr_t clothesDesc =
        *reinterpret_cast<uintptr_t*>(playerData + 0x08);

    FLog(
        "[REBUILD DEBUG] playerData+0x08 clothesDesc=%p",
        (void*)clothesDesc
    );

    if (!clothesDesc)
    {
        FLog("[REBUILD DEBUG] ERRO: clothesDesc=NULL");
        return;
    }

    int16_t modelId =
        *reinterpret_cast<int16_t*>(ped + 0x32);

    FLog(
        "[REBUILD DEBUG] modelId=%d (0x%X)",
        static_cast<int>(modelId),
        static_cast<unsigned int>(
            static_cast<uint16_t>(modelId)
        )
    );

    uintptr_t defaultClothes =
        g_libGTASA + 0xC3EBA0;

    FLog(
        "[REBUILD DEBUG] defaultClothes=%p",
        (void*)defaultClothes
    );

    FLog(
        "[REBUILD DEBUG] ConstructPedModel=%p",
        (void*)(g_libGTASA + 0x541764)
    );

    FLog("[REBUILD DEBUG] ===== STEP 3 OK =====");
}
////////////////////////-------------------------------------
void DebugRebuildStep2(CPlayerPedGta* player)
{
    FLog("[REBUILD DEBUG] ===== STEP 2 =====");

    if (!player)
    {
        FLog("[REBUILD DEBUG] player=NULL");
        return;
    }

    uintptr_t ped =
        reinterpret_cast<uintptr_t>(player);

    uintptr_t vtable =
        *reinterpret_cast<uintptr_t*>(ped);

    FLog(
        "[REBUILD DEBUG] ped=%p",
        (void*)ped
    );

    FLog(
        "[REBUILD DEBUG] vtable=%p",
        (void*)vtable
    );

    if (!vtable)
    {
        FLog("[REBUILD DEBUG] ERRO: vtable=NULL");
        return;
    }

    uintptr_t method48 =
        *reinterpret_cast<uintptr_t*>(
            vtable + 0x48
        );

    FLog(
        "[REBUILD DEBUG] vtable+0x48=%p",
        (void*)method48
    );

    if (!method48)
    {
        FLog(
            "[REBUILD DEBUG] ERRO: método vtable+0x48=NULL"
        );
        return;
    }

    // Verificar se o endereço pertence à libGTASA.
    uintptr_t gtaBase =
        reinterpret_cast<uintptr_t>(g_libGTASA);

    uintptr_t gtaEnd =
        gtaBase + 0x9000000;

    if (method48 >= gtaBase && method48 < gtaEnd)
    {
        FLog(
            "[REBUILD DEBUG] método parece estar dentro de libGTASA"
        );

        FLog(
            "[REBUILD DEBUG] offset GTA=0x%lX",
            (unsigned long)(method48 - gtaBase)
        );
    }
    else
    {
        FLog(
            "[REBUILD DEBUG] método FORA da faixa estimada da libGTASA"
        );
    }

    FLog("[REBUILD DEBUG] ===== STEP 2 OK =====");
}
//////============================×==================//
static constexpr uintptr_t ADDR_ANIM_EXTRACT = 0x46AEF4;
static constexpr uintptr_t ADDR_GET_TASK_SECONDARY = 0x21D590;

void DebugRebuildStep1(CPlayerPedGta* player)
{
    FLog("[REBUILD DEBUG] ===== STEP 1 =====");

    if (!player)
    {
        FLog("[REBUILD DEBUG] player=NULL");
        return;
    }

    uintptr_t ped =
        reinterpret_cast<uintptr_t>(player);

    uintptr_t clump =
        *reinterpret_cast<uintptr_t*>(ped + 0x20);

    uintptr_t taskManager =
        *reinterpret_cast<uintptr_t*>(ped + 0x538);

    uintptr_t playerData =
        *reinterpret_cast<uintptr_t*>(ped + 0x540);

    FLog(
        "[REBUILD DEBUG] ped=%p",
        (void*)ped
    );

    FLog(
        "[REBUILD DEBUG] clump=%p",
        (void*)clump
    );

    FLog(
        "[REBUILD DEBUG] taskManager=%p",
        (void*)taskManager
    );

    FLog(
        "[REBUILD DEBUG] playerData=%p",
        (void*)playerData
    );

    if (!clump)
    {
        FLog("[REBUILD DEBUG] ERRO clump=NULL");
        return;
    }

    if (!taskManager)
    {
        FLog("[REBUILD DEBUG] ERRO taskManager=NULL");
        return;
    }

    // ---------------------------------------------------------
    // NÃO chamar ExtractAssociations ainda.
    // Ele é destrutivo.
    // ---------------------------------------------------------

    FLog(
        "[REBUILD DEBUG] ExtractAssociations seria chamado aqui: %p",
        (void*)(g_libGTASA + ADDR_ANIM_EXTRACT)
    );

    // ---------------------------------------------------------
    // GetTaskSecondary(5)
    //
    // Native:
    //
    // ldr x8,[player+0x538]
    // add x0,x8,#8
    // mov w1,#5
    // bl GetTaskSecondary
    // ---------------------------------------------------------

    using FnGetTaskSecondary =
        void* (*)(void*, int);

    auto getTaskSecondary =
        reinterpret_cast<FnGetTaskSecondary>(
            g_libGTASA + ADDR_GET_TASK_SECONDARY
        );

    void* task =
        getTaskSecondary(
            reinterpret_cast<void*>(taskManager + 0x8),
            5
        );

    FLog(
        "[REBUILD DEBUG] GetTaskSecondary(5)=%p",
        task
    );

    FLog("[REBUILD DEBUG] ===== STEP 1 OK =====");
}
///////////////////////////////////////////////////

static constexpr uintptr_t ADDR_ANIM_GET_NUM_ASSOC = 0x46AE54;

void DebugPlayerAnimState(CPlayerPedGta* player)
{
    FLog("[ANIM DEBUG] ===== INICIO =====");

    if (!player)
    {
        FLog("[ANIM DEBUG] player=NULL");
        return;
    }

    uintptr_t playerAddr = reinterpret_cast<uintptr_t>(player);

    uintptr_t clump =
        *reinterpret_cast<uintptr_t*>(playerAddr + 0x20);

    FLog(
        "[ANIM DEBUG] player=%p clump=%p",
        (void*)playerAddr,
        (void*)clump
    );

    if (!clump)
    {
        FLog("[ANIM DEBUG] ERRO: clump=NULL");
        return;
    }

    // ---------------------------------------------------------
    // RpAnimBlendClumpGetNumAssociations
    // ---------------------------------------------------------

    using FnGetNum = int (*)(void*);

    auto getNum = reinterpret_cast<FnGetNum>(
        g_libGTASA + ADDR_ANIM_GET_NUM_ASSOC
    );

    int count = getNum(reinterpret_cast<void*>(clump));

    FLog(
        "[ANIM DEBUG] NumAssociations=%d",
        count
    );

    // ---------------------------------------------------------
    // Descobrir ClumpOffset exatamente como o código nativo
    //
    // Native:
    //
    // adrp x8, 0x84b000
    // ldr  x8, [x8,#0x148]
    // ldrsw x8,[x8]
    //
    // ---------------------------------------------------------

    uintptr_t offsetPointerAddress =
        g_libGTASA + 0x84B000 + 0x148;

    uintptr_t offsetPointer =
        *reinterpret_cast<uintptr_t*>(
            offsetPointerAddress
        );

    FLog(
        "[ANIM DEBUG] offsetPointerAddress=%p",
        (void*)offsetPointerAddress
    );

    FLog(
        "[ANIM DEBUG] offsetPointer=%p",
        (void*)offsetPointer
    );

    if (!offsetPointer)
    {
        FLog(
            "[ANIM DEBUG] ERRO: offsetPointer=NULL"
        );

        FLog("[ANIM DEBUG] ===== FIM =====");
        return;
    }

    int32_t clumpOffset =
        *reinterpret_cast<int32_t*>(
            offsetPointer
        );

    FLog(
        "[ANIM DEBUG] ClumpOffset runtime=0x%X (%d)",
        static_cast<unsigned int>(clumpOffset),
        static_cast<int>(clumpOffset)
    );

    // ---------------------------------------------------------
    // Validar offset antes de acessar clump + offset
    // ---------------------------------------------------------

    if (clumpOffset < -0x100000 ||
        clumpOffset > 0x100000)
    {
        FLog(
            "[ANIM DEBUG] ERRO: ClumpOffset suspeito: 0x%X",
            static_cast<unsigned int>(clumpOffset)
        );

        FLog("[ANIM DEBUG] ===== FIM =====");
        return;
    }

    uintptr_t animDataAddress =
        clump + static_cast<intptr_t>(clumpOffset);

    FLog(
        "[ANIM DEBUG] animDataAddress=%p",
        (void*)animDataAddress
    );

    uintptr_t animData =
        *reinterpret_cast<uintptr_t*>(
            animDataAddress
        );

    FLog(
        "[ANIM DEBUG] animData=%p",
        (void*)animData
    );

    if (!animData)
    {
        FLog(
            "[ANIM DEBUG] ERRO: animData=NULL"
        );

        FLog("[ANIM DEBUG] ===== FIM =====");
        return;
    }

    // ---------------------------------------------------------
    // Mesmo teste utilizado pelo native IsInitialized:
    //
    // ldr w8,[x8,#0x10]
    // cmp w8,#0
    // ---------------------------------------------------------

    uint32_t initialized =
        *reinterpret_cast<uint32_t*>(
            animData + 0x10
        );

    FLog(
        "[ANIM DEBUG] animData+0x10=%u",
        initialized
    );

    // ---------------------------------------------------------
    // Primeiro elemento da lista de associações
    // ---------------------------------------------------------

    uintptr_t associationHead =
        *reinterpret_cast<uintptr_t*>(
            animData
        );

    FLog(
        "[ANIM DEBUG] associationHead=%p",
        (void*)associationHead
    );

    FLog("[ANIM DEBUG] ===== FIM =====");
}
static constexpr uintptr_t ADDR_CLOTHES_REBUILD_PLAYER = 0x540CDC;
static constexpr uintptr_t ADDR_CLOTHES_CONSTRUCT_PED_MODEL = 0x541764;
static constexpr uintptr_t ADDR_CLOTHES_BUILDER_CREATE_SKINNED_CLUMP = 0x5424F0;
static constexpr uintptr_t ADDR_CLOTHES_BUILDER_GET_CLOTHES_TEXTURE = 0x5437B8;

static void (*CPedClothesDesc__SetTextureAndModel)(
        void* pThis,
        const char* texture,
        const char* model,
        int component
);

static void QueuePendingPlayerClothesRebuild(CPlayerPedGta* player)
{
    if (!player)
    {
        FLog("[CLOTHES QUEUE] player=NULL; pedido ignorado");
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_PendingClothesMutex);
        g_PendingClothesRequest.player = player;
        g_PendingClothesRequest.applyClothesChange = false;
        g_PendingClothesRequest.texture = nullptr;
        g_PendingClothesRequest.model = nullptr;
        g_PendingClothesRequest.component = -1;
    }
    FLog("[CLOTHES QUEUE] rebuild armazenado player=%p; aguardando CGame::Process", player);
}

static void QueuePendingPlayerClothesChange(
    CPlayerPedGta* player,
    const char* texture,
    const char* model,
    int component)
{
    if (!player || !texture || !model || component < 0 || component >= CLOTHES_NUM_COMPONENTS)
    {
        FLog("[CLOTHES QUEUE] pedido inválido (component deve ser 0..17) player=%p texture=%s model=%s component=%d",
             player, texture ? texture : "(null)", model ? model : "(null)", component);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_PendingClothesMutex);
        g_PendingClothesRequest.player = player;
        g_PendingClothesRequest.applyClothesChange = true;
        g_PendingClothesRequest.texture = texture;
        g_PendingClothesRequest.model = model;
        g_PendingClothesRequest.component = component;
    }
    FLog("[CLOTHES QUEUE] troca armazenada player=%p texture=%s model=%s component=%d; aguardando CGame::Process",
         player, texture, model, component);
}

// Keep the existing helper safe as well: it queues, never rebuilds immediately.
void RebuildPlayerClothes(CPlayerPedGta* player)
{
    QueuePendingPlayerClothesRebuild(player);
}
void TestPlayerClothesDescHG()
{
    FLog("[CLOTHES TEST] ===== INICIO =====");

	CPlayerPedGta* player = FindPlayerPed(-1);
    if (!player)
    {
        FLog("[CLOTHES TEST] player=NULL");
        FLog("[CLOTHES TEST] ===== FIM =====");
        return;
    }
	DebugRebuildStep1(player);
	DebugRebuildStep2(player);
	DebugRebuildStep3(player);
	DebugRebuildStep4(player);
    FLog("[CLOTHES TEST] ===== FIM =====");
}


// ============================================================
// DEBUG DA PRÓXIMA ETAPA - CClothesBuilder::GetClothesTexture
//
// Objetivo:
// descobrir qual busca de textura/modelo é a última concluída antes
// de um possível travamento dentro de CreateSkinnedClump.
//
// O hook fica SILENCIOSO fora do /testeclothes.
// Não altera nenhum retorno/argumento.
// ============================================================

static void* (*CClothesBuilder__GetClothesTexture)(
    unsigned int modelHash,
    const char* textureName
);

static void* CClothesBuilder__GetClothesTexture_hook(
    unsigned int modelHash,
    const char* textureName
)
{
    if (g_ClothesBuildDebugActive.load(std::memory_order_acquire))
    {
        FLog(
            "[CLOTHES TEX] ENTER hash=0x%08X name=%s",
            modelHash,
            textureName ? textureName : "(null)"
        );
    }

    if (!CClothesBuilder__GetClothesTexture)
    {
        if (g_ClothesBuildDebugActive.load(std::memory_order_acquire))
            FLog("[CLOTHES TEX] original NULL; textura retornada como NULL");
        return nullptr;
    }

    void* result = CClothesBuilder__GetClothesTexture(
        modelHash,
        textureName
    );

    if (g_ClothesBuildDebugActive.load(std::memory_order_acquire))
    {
        FLog(
            "[CLOTHES TEX] RETURN hash=0x%08X name=%s texture=%p",
            modelHash,
            textureName ? textureName : "(null)",
            result
        );
    }

    return result;
}

// ============================================================
// DEBUG: CClothes::ConstructPedModel
// GTA SA Mobile 2.10
// Offset: 0x541764
//
// Assinatura nativa observada:
// bool CClothes::ConstructPedModel(
//     unsigned int modelId,
//     CPedClothesDesc const& clothes,
//     CPedClothesDesc const* defaultClothes,
//     bool force
// );
//
// IMPORTANTE:
// - O retorno e bool/sucesso, NAO um RpClump*.
// - O clump interno e criado/atualizado por CreateSkinnedClump.
// - Este hook somente registra os argumentos e o retorno.
// ============================================================

static bool (*CClothes__ConstructPedModel)(
    unsigned int modelId,
    void* clothes,
    void* defaultClothes,
    bool force
);

static void DumpClothesBrief(
    const char* tag,
    void* clothes
)
{
    if (!clothes)
    {
        FLog(
            "[CLOTHES DESC] %s=NULL",
            tag ? tag : "(null)"
        );
        return;
    }

    uint32_t* d = reinterpret_cast<uint32_t*>(clothes);

    FLog(
        "[CLOTHES DESC] %s ptr=%p",
        tag ? tag : "(null)",
        clothes
    );

    FLog(
        "[CLOTHES DESC] %s models=%08X %08X %08X %08X %08X",
        tag ? tag : "(null)",
        d[0], d[1], d[2], d[3], d[4]
    );

    FLog(
        "[CLOTHES DESC] %s textures=%08X %08X %08X %08X",
        tag ? tag : "(null)",
        d[10], d[11], d[12], d[13]
    );

    FLog(
        "[CLOTHES DESC] %s stats70=%f stats74=%f",
        tag ? tag : "(null)",
        *reinterpret_cast<float*>(
            reinterpret_cast<uintptr_t>(clothes) + 0x70
        ),
        *reinterpret_cast<float*>(
            reinterpret_cast<uintptr_t>(clothes) + 0x74
        )
    );
}

// Runs after the original CGame::Process call returns. We remove the request
// from the shared slot first, validate the current player, then optionally
// update its CPedClothesDesc and call the native RebuildPlayer exactly once.
static void ProcessPendingPlayerClothesRebuild()
{
    PendingPlayerClothesRequest request{};
    {
        std::lock_guard<std::mutex> lock(g_PendingClothesMutex);
        request = g_PendingClothesRequest;
        g_PendingClothesRequest = PendingPlayerClothesRequest{};
    }

    if (!request.player)
        return;

    if (!g_libGTASA)
    {
        FLog("[CLOTHES DEFERRED] g_libGTASA=NULL; pedido descartado");
        return;
    }

    CPlayerPedGta* currentPlayer = FindPlayerPed(-1);
    if (!currentPlayer || currentPlayer != request.player)
    {
        FLog("[CLOTHES DEFERRED] player mudou (pedido=%p atual=%p); pedido descartado",
             request.player, currentPlayer);
        return;
    }

    CPlayerPedData* playerData = currentPlayer->m_pPlayerData;
    if (!playerData || !playerData->m_pPedClothesDesc)
    {
        FLog("[CLOTHES DEFERRED] playerData/clothesDesc=NULL; pedido descartado player=%p",
             currentPlayer);
        return;
    }

    CPedClothesDesc* clothes = playerData->m_pPedClothesDesc;
    bool descriptorChanged = false;

    if (request.applyClothesChange)
    {
        if (!CPedClothesDesc__SetTextureAndModel)
        {
            FLog("[CLOTHES DEFERRED] setter trampoline NULL; pedido descartado antes de alterar o descritor");
            return;
        }

        // Current test uses component 2. The offsets reflect this build's
        // CPedClothesDesc layout: models at 0x00, textures at 0x28.
        const uintptr_t descAddress = reinterpret_cast<uintptr_t>(clothes);
        // componente (textura) != slot de modelo: pernas=2 -> slot 3, sapatos=3 -> slot 4, tatuagens sem modelo
        const int modelSlot = CPedClothesDesc::ModelSlotForComponent(request.component);
        const uint32_t oldModel = modelSlot >= 0 ? *reinterpret_cast<uint32_t*>(descAddress + modelSlot * sizeof(uint32_t)) : 0;
        const uint32_t oldTexture = *reinterpret_cast<uint32_t*>(descAddress + 0x28 + request.component * sizeof(uint32_t));

        FLog("[CLOTHES DEFERRED] SET BEFORE player=%p desc=%p component=%d model=0x%08X texture=0x%08X textureName=%s modelName=%s",
             currentPlayer, clothes, request.component, oldModel, oldTexture,
             request.texture ? request.texture : "(null)", request.model ? request.model : "(null)");
        DumpClothesBrief("DEFERRED_BEFORE_SET", clothes);

        CPedClothesDesc__SetTextureAndModel(
            clothes, request.texture, request.model, request.component);

        const uint32_t newModel = modelSlot >= 0 ? *reinterpret_cast<uint32_t*>(descAddress + modelSlot * sizeof(uint32_t)) : 0;
        const uint32_t newTexture = *reinterpret_cast<uint32_t*>(descAddress + 0x28 + request.component * sizeof(uint32_t));
        descriptorChanged = (oldModel != newModel) || (oldTexture != newTexture);

        FLog("[CLOTHES DEFERRED] SET AFTER component=%d model=0x%08X texture=0x%08X changed=%d",
             request.component, newModel, newTexture, descriptorChanged ? 1 : 0);
        DumpClothesBrief("DEFERRED_AFTER_SET", clothes);

        if (!descriptorChanged)
        {
            FLog("[CLOTHES DEFERRED] descriptor não mudou; RebuildPlayer não será chamado");
            return;
        }
    }

    using RebuildFn = void (*)(void*, bool);
    RebuildFn rebuild = reinterpret_cast<RebuildFn>(
        g_libGTASA + ADDR_CLOTHES_REBUILD_PLAYER);

    FLog("[CLOTHES DEFERRED] ENTER player=%p data=%p desc=%p fn=%p ignoreFatMuscle=0 change=%d",
         currentPlayer, playerData, clothes, reinterpret_cast<void*>(rebuild),
         request.applyClothesChange ? 1 : 0);
    DumpClothesBrief("DEFERRED_BEFORE_REBUILD", clothes);

    // Keep the detailed internal hooks quiet during ordinary gameplay.
    g_ClothesBuildDebugActive.store(true, std::memory_order_release);
    rebuild(static_cast<void*>(currentPlayer), false);
    g_ClothesBuildDebugActive.store(false, std::memory_order_release);

    // Re-fetch player data after rebuilding instead of assuming its storage
    // stayed at the same address during native model reconstruction.
    CPlayerPedData* playerDataAfter = currentPlayer->m_pPlayerData;
    CPedClothesDesc* clothesAfter = playerDataAfter ? playerDataAfter->m_pPedClothesDesc : nullptr;
    DumpClothesBrief("DEFERRED_AFTER_REBUILD", clothesAfter);
    FLog("[CLOTHES DEFERRED] RETURN RebuildPlayer terminou");
}

static bool CClothes__ConstructPedModel_hook(
    unsigned int modelId,
    void* clothes,
    void* defaultClothes,
    bool force)
{
    const bool debug = g_ClothesBuildDebugActive.load(std::memory_order_acquire);
    if (debug)
    {
        FLog("[CLOTHES CONSTRUCT] ENTER modelId=%u (0x%X) clothes=%p default=%p force=%d original=%p",
             modelId, modelId, clothes, defaultClothes, force ? 1 : 0,
             reinterpret_cast<void*>(CClothes__ConstructPedModel));
        DumpClothesBrief("construct_clothes", clothes);
        DumpClothesBrief("construct_default", defaultClothes);
    }

    if (!CClothes__ConstructPedModel)
    {
        if (debug)
            FLog("[CLOTHES CONSTRUCT] original NULL; retorno false para evitar chamada nula");
        return false;
    }

    bool result = CClothes__ConstructPedModel(modelId, clothes, defaultClothes, force);
    if (debug)
        FLog("[CLOTHES CONSTRUCT] RETURN rawValue=%d", result ? 1 : 0);
    return result;
}

// ============================================================
// DEBUG: CClothesBuilder::CreateSkinnedClump
// GTA SA Mobile 2.10
// Offset: 0x5424F0
// ============================================================

static void* (*CClothesBuilder__CreateSkinnedClump)(
    void* clump,
    void* texDictionary,
    void* clothes,
    void* defaultClothes,
    bool flag
);

static void* CClothesBuilder__CreateSkinnedClump_hook(
    void* clump,
    void* texDictionary,
    void* clothes,
    void* defaultClothes,
    bool flag)
{
    const bool debug = g_ClothesBuildDebugActive.load(std::memory_order_acquire);
    if (debug)
    {
        FLog("[CLOTHES BUILD] ENTER clump=%p texDict=%p clothes=%p default=%p flag=%d original=%p",
             clump, texDictionary, clothes, defaultClothes, flag ? 1 : 0,
             reinterpret_cast<void*>(CClothesBuilder__CreateSkinnedClump));
        DumpClothesBrief("build_clothes", clothes);
        DumpClothesBrief("build_default", defaultClothes);
    }

    if (!CClothesBuilder__CreateSkinnedClump)
    {
        if (debug)
            FLog("[CLOTHES BUILD] original NULL; retorno NULL para evitar chamada nula");
        return nullptr;
    }

    void* result = CClothesBuilder__CreateSkinnedClump(
        clump, texDictionary, clothes, defaultClothes, flag);
    if (debug)
        FLog("[CLOTHES BUILD] RETURN result=%p", result);
    return result;
}

static void CPedClothesDesc__SetTextureAndModel_hook(
        void* pThis,
        const char* texture,
        const char* model,
        int component)
{
    FLog(
        "[CLOTHES] this=%p texture=%s model=%s component=%d",
        pThis,
        texture ? texture : "(null)",
        model ? model : "(null)",
        component
    );

    if (!CPedClothesDesc__SetTextureAndModel)
    {
        FLog("[CLOTHES] original/trampoline NULL; setter ignorado para evitar chamada nula");
        return;
    }

    // Keep the native setter as a transparent passthrough. Rebuild is queued
    // separately and never invoked from this hook.
    CPedClothesDesc__SetTextureAndModel(
        pThis,
        texture,
        model,
        component
    );
}

void TestPlayerClothesDesc()
{
    FLog("[CLOTHES TEST F] ===== INICIO =====");

    CPlayerPedGta* player = FindPlayerPed(-1);
    if (!player)
    {
        FLog("[CLOTHES TEST F] player=NULL");
        FLog("[CLOTHES TEST F] ===== FIM =====");
        return;
    }

    if (!g_ClothesFrameTickActive)
    {
        FLog("[CLOTHES TEST F] tick por frame (CGame::Process) ainda nao rodou; NÃO enfileirando e NÃO alterando roupas");
        FLog("[CLOTHES TEST F] ===== FIM =====");
        return;
    }

    if (!CPedClothesDesc__SetTextureAndModel)
    {
        FLog("[CLOTHES TEST F] setter trampoline NULL; NÃO enfileirando");
        FLog("[CLOTHES TEST F] ===== FIM =====");
        return;
    }

    if (!CClothes__ConstructPedModel ||
        !CClothesBuilder__CreateSkinnedClump ||
        !CClothesBuilder__GetClothesTexture)
    {
        FLog("[CLOTHES TEST F] hook original/trampoline de rebuild incompleto; não alterando roupas");
        FLog("[CLOTHES TEST F] Construct=%p Build=%p Texture=%p",
             reinterpret_cast<void*>(CClothes__ConstructPedModel),
             reinterpret_cast<void*>(CClothesBuilder__CreateSkinnedClump),
             reinterpret_cast<void*>(CClothesBuilder__GetClothesTexture));
        FLog("[CLOTHES TEST F] ===== FIM =====");
        return;
    }

    CPlayerPedData* playerData = player->m_pPlayerData;
    if (!playerData || !playerData->m_pPedClothesDesc)
    {
        FLog("[CLOTHES TEST F] playerData/clothesDesc=NULL");
        FLog("[CLOTHES TEST F] ===== FIM =====");
        return;
    }

    FLog("[CLOTHES TEST F] player=%p data=%p desc=%p", player, playerData,
         playerData->m_pPedClothesDesc);
    FLog("[CLOTHES TEST F] pedido: SetTextureAndModel(\"shortskhaki\", \"shorts\", 2) + RebuildPlayer(false)");
    QueuePendingPlayerClothesChange(player, "shortskhaki", "shorts", 2);
    FLog("[CLOTHES TEST F] somente enfileirado; descritor/modelo serão alterados após CGame::Process");
    FLog("[CLOTHES TEST F] ===== FIM =====");
}

#include <EGL/egl.h>
#include <GLES2/gl2.h>   // If using OpenGL ES 2.0 or 3.0
void SetUpGLHooks();
void InstallSortLodsFix();
void InstallSkinHierarchyFix();

// ---------------------------------------------------------------------------------------------------------------------------
// ARM64: portes dos hooks "anti-nulo" que eram InstallPLT em offsets de 32 bits. Instalados por SIMBOLO (inline hook no inicio da
// funcao). So guardas de ponteiro nulo: sem endereco de retorno, sem layout de struct 32-bit. Cada um loga se achou o simbolo.
// ---------------------------------------------------------------------------------------------------------------------------
namespace Arm64Guards
{
	static uintptr_t (*o_RwFrameAddChild)(uintptr_t, uintptr_t) = nullptr;
	static uintptr_t h_RwFrameAddChild(uintptr_t parent, uintptr_t child) { if (!parent || !child) return 0; return o_RwFrameAddChild(parent, child); }

	static int (*o_RwTextureDestroy)(uintptr_t) = nullptr;
	static int h_RwTextureDestroy(uintptr_t tex) { if (tex == 0 || tex == (uintptr_t)-1) return 0; return o_RwTextureDestroy(tex); }

	static void* (*o_rpMaterialListDeinitialize)(RpMaterialList*) = nullptr;
	static void* h_rpMaterialListDeinitialize(RpMaterialList* l) { if (!l || !l->materials) return nullptr; return o_rpMaterialListDeinitialize(l); }

	static void (*o_RenderRoadsignAtomic)(uintptr_t, uintptr_t) = nullptr;
	static void h_RenderRoadsignAtomic(uintptr_t atomic, uintptr_t pos) { if (!atomic) return; o_RenderRoadsignAtomic(atomic, pos); }

	static void (*o_UncompressAnimation)(uintptr_t) = nullptr;
	static void h_UncompressAnimation(uintptr_t hier) { if (!hier) return; o_UncompressAnimation(hier); }

	static void Install1(const char* name, const char* sym, void* hook, void** orig)
	{
		const uintptr_t p = CHook::getSymSoft(sym);
		if (!p) { FLog("[ARM64] guarda %s: simbolo %s nao encontrado - ignorado", name, sym); return; }
		CHook::InlineHook((void*)p, hook, orig);
		FLog("[ARM64] guarda %s @%p: %s", name, (void*)p, *orig ? "instalada" : "FALHOU");
	}

	void Install()
	{
		Install1("RwFrameAddChild", "_Z15RwFrameAddChildP7RwFrameS0_", (void*)h_RwFrameAddChild, (void**)&o_RwFrameAddChild);
		Install1("RwTextureDestroy", "_Z16RwTextureDestroyP9RwTexture", (void*)h_RwTextureDestroy, (void**)&o_RwTextureDestroy);
		Install1("rpMaterialListDeinitialize", "_Z27_rpMaterialListDeinitializeP14RpMaterialList", (void*)h_rpMaterialListDeinitialize, (void**)&o_rpMaterialListDeinitialize);
		Install1("RenderRoadsignAtomic", "_ZN18CCustomRoadsignMgr20RenderRoadsignAtomicEP8RpAtomicRK7CVector", (void*)h_RenderRoadsignAtomic, (void**)&o_RenderRoadsignAtomic);
		Install1("UncompressAnimation", "_ZN12CAnimManager19UncompressAnimationEP19CAnimBlendHierarchy", (void*)h_UncompressAnimation, (void**)&o_UncompressAnimation);
	}
}

void InstallHooks()
{
InstallSortLodsFix();
InstallSkinHierarchyFix();     // hierarquia HAnim em todos os atomics skinned do clone (cabelo novo no skin.dff de 2 geometrias)
if (Diag::On("dff")) CustomSkinStream::Install();
CHook::InlineHook(
    "_Z25HandleTextureEnhancementsP8RwRaster",
    &HandleTextureEnhancements_hook,
    &HandleTextureEnhancements_original
);

// CJ real / skin: com clothes=0 no SAMP/diag.ini os 4 ganchos de roupas NAO sao instalados (o jogo usa o caminho nativo; os ponteiros ficam nulos e todo uso ja checa null)
if (Diag::On("clothes"))
{
CHook::InlineHook(
    "_ZN15CPedClothesDesc18SetTextureAndModelEPKcS1_i",
    &CPedClothesDesc__SetTextureAndModel_hook,
    &CPedClothesDesc__SetTextureAndModel
);
FLog("[CLOTHES HOOK] SetTextureAndModel original/trampoline=%p",
     reinterpret_cast<void*>(CPedClothesDesc__SetTextureAndModel));

// Frame callback: NAO instalar InstallPLT em g_libGTASA+0x66FE58. Esse endereco esta em
// .text, dentro de CAutomobile::HydraulicControl(), nao na GOT (a GOT real de CGame::Process
// e 0x840198). O tick agora e chamado por CGame::Process() (game.cpp) via ClothesFrameTick().
FLog("[CLOTHES FRAME] tick por frame: CGame::Process() -> ClothesFrameTick()");

// RebuildPlayer, ConstructPedModel and GetClothesTexture offsets were confirmed
// in this build's symbol table. CreateSkinnedClump keeps the address already used
// by the earlier isolated-clothes experiment in this same project.
CHook::InlineHook(
    g_libGTASA + ADDR_CLOTHES_CONSTRUCT_PED_MODEL,
    &CClothes__ConstructPedModel_hook,
    &CClothes__ConstructPedModel
);
FLog("[CLOTHES HOOK] ConstructPedModel original/trampoline=%p",
     reinterpret_cast<void*>(CClothes__ConstructPedModel));
CHook::InlineHook(
    g_libGTASA + ADDR_CLOTHES_BUILDER_CREATE_SKINNED_CLUMP,
    &CClothesBuilder__CreateSkinnedClump_hook,
    &CClothesBuilder__CreateSkinnedClump
);
FLog("[CLOTHES HOOK] CreateSkinnedClump original/trampoline=%p",
     reinterpret_cast<void*>(CClothesBuilder__CreateSkinnedClump));
CHook::InlineHook(
    g_libGTASA + ADDR_CLOTHES_BUILDER_GET_CLOTHES_TEXTURE,
    &CClothesBuilder__GetClothesTexture_hook,
    &CClothesBuilder__GetClothesTexture
);
FLog("[CLOTHES HOOK] GetClothesTexture original/trampoline=%p",
     reinterpret_cast<void*>(CClothesBuilder__GetClothesTexture));
}
else
{
    FLog("[CLOTHES HOOK] DESLIGADO pelo diag (clothes=0): ganchos de roupas nao instalados");
}
/*FLog("[RADAR DEBUG] ANTES CHud::Initialise hook");
CHook::InlineHook(
    g_libGTASA + 0x55C1C8,
    &CHud__Initialise_hook,
    &CHud__Initialise
);
FLog(
    "[RADAR DEBUG] DEPOIS CHud::Initialise hook original=%p",
    (void*)CHud__Initialise
);*/

CHook::InlineHook(
    "_ZN6CRadar13DrawRadarMaskEv",
    &CRadar__DrawRadarMask_hook,
    &CRadar__DrawRadarMask
);

CHook::InlineHook(
    "_ZN9CSprite2d15SetMaskVerticesEiPff",
    &CSprite2d__SetMaskVertices_hook,
    &CSprite2d__SetMaskVertices
);

CHook::InlineHook(
    "_ZN9CSprite2d10SetTextureEPc",
    &CSprite2d__SetTexture_hook,
    &CSprite2d__SetTexture
);


    //SetUpGLHooks();
CHook::InlineHook(
        "_ZN4CHud9DrawRadarEv",
        &CHud__DrawRadar_hook,
        &CHud__DrawRadar
    );

CHook::Redirect("_Z13Render2dStuffv", &Render2dStuff);
    CHook::Redirect("_Z13RenderEffectsv", &RenderEffects);
    CHook::InlineHook("_Z14AND_TouchEventiiii", &AND_TouchEvent_hook, &AND_TouchEvent);
    CHook::InlineHook("_ZN10MobileMenu12InitForPauseEv", &MobileMenu__InitForPause_hook, &MobileMenu__InitForPause);
    CHook::InlineHook("_ZN10CSkidmarks6RenderEv", &CSkidmarks__Render_hook, &CSkidmarks__Render);

    // Camera: desativa o zoom por pinca (2 dedos), guarda o nivel em settings.ini e habilita /camera
    CCameraZoom::Init();
    // Camera: colisao com parede/chao na camera de seguir (a pe e veiculo); /camera guard on|off
    CamGuard::Init();

    // Segurar o HUD (menu nativo de stats) -> abre /roupas ; soltar -> /roupas fechar
    CHook::InlineHook("_ZN4CPad20GetDisplayVitalStatsEP4CPed",
                      &CPad__GetDisplayVitalStats_hook,
                      &CPad__GetDisplayVitalStats);

    // Remove o icone de arma e a municao nativos (a WeaponBar substitui). `ret` no inicio
    // das duas funcoes void: nada e desenhado e nenhum render state e alterado.
    if (kHideNativeWeaponHud)
    {
        CHook::RET("_ZN17CWidgetPlayerInfo14DrawWeaponIconEP4CPed5CRectf");
        CHook::RET("_ZN17CWidgetPlayerInfo8DrawAmmoEP4CPed5CRectf");
    }

    // Remove a barra de vida e a de colete nativas (void RenderHealthBar(int, float) / RenderArmorBar).
    if (kHideNativeHealthHud)
    {
        CHook::RET("_ZN17CWidgetPlayerInfo15RenderHealthBarEif");
        CHook::RET("_ZN17CWidgetPlayerInfo14RenderArmorBarEif");
    }

    CHook::Redirect("_ZN11CHudColours12GetIntColourEh", &CHudColours__GetIntColour); // dangerous
    CHook::Redirect("_ZN6CRadar19GetRadarTraceColourEjhh", &CRadar__GetRadarTraceColor); // dangerous
    CHook::InlineHook("_ZN6CRadar12SetCoordBlipE9eBlipType7CVectorj12eBlipDisplayPc", &CRadar__SetCoordBlip_hook, &CRadar__SetCoordBlip);
    CHook::InlineHook("_ZN6CRadar24ShowRadarTraceWithHeightEffjhhhhh", &CRadar__ShowRadarTraceWithHeight_hook, &CRadar__ShowRadarTraceWithHeight);
    CHook::InlineHook("_ZN6CRadar20DrawRadarGangOverlayEb", & CRadar_DrawRadarGangOverlay_hook, &CRadar_DrawRadarGangOverlay);
    if (Diag::On("radarskin")) RadarSkin::InstallHooks();   // tiles PNG no radar nativo (volta ao nativo se faltar PNG ou /radarskin off)

    CHook::Redirect("_Z10GetTexturePKc", &CUtil::GetTexture);

    CHook::InlineHook("_ZN14MainMenuScreen6OnExitEv", &MainMenuScreen__OnExit_hook, &MainMenuScreen__OnExit);

    CHook::InlineHook("_ZN17CTaskSimpleUseGun17RemoveStanceAnimsEP4CPedf", &CTaskSimpleUseGun__RemoveStanceAnims_hook, &CTaskSimpleUseGun__RemoveStanceAnims);

    Weapskin_InstallHooks();   // skin de arma: troca do modelo da mao + som proprio do tiro
    CarPlate::InstallHooks();   // placa Mercosul dinamica por veiculo (se falhar, patches.cpp mantem os 'ret' nativos)

    // Bullet sync
    CHook::InlineHook("_ZN7CWeapon14FireInstantHitEP7CEntityP7CVectorS3_S1_S3_S3_bb", &CWeapon__FireInstantHit_hook, &CWeapon__FireInstantHit);
    CHook::InlineHook("_ZN7CWeapon10FireSniperEP4CPedP7CEntityP7CVector", &CWeapon__FireSniper_hook, &CWeapon__FireSniper);
    CHook::InlineHook("_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbb", &CWorld__ProcessLineOfSight_hook, &CWorld__ProcessLineOfSight);
    CHook::InlineHook("_ZN28CPedDamageResponseCalculator21ComputeDamageResponseEP4CPedR18CPedDamageResponseb", &CPedDamageResponseCalculator__ComputeDamageResponse_hook, &CPedDamageResponseCalculator__ComputeDamageResponse);
    CHook::InlineHook("_ZN7CWeapon18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntity11eWeaponTypeS6_bbbbbbb", &CWeapon__ProcessLineOfSight_hook, &CWeapon__ProcessLineOfSight);
    CHook::InlineHook("_ZN11CBulletInfo9AddBulletEP7CEntity11eWeaponType7CVectorS3_", &CBulletInfo_AddBullet_hook, &CBulletInfo_AddBullet);

    //CHook::InlineHook("_ZN11CFileLoader18LoadObjectInstanceEPKc", &CFileLoader__LoadObjectInstance_hook, &CFileLoader__LoadObjectInstance);

    CHook::InlineHook("_ZN6CRadar9ClearBlipEi", &CRadar_ClearBlip_hook, &CRadar_ClearBlip);

    CHook::InlineHook("_ZN10CCollision19ProcessVerticalLineERK8CColLineRK7CMatrixR9CColModelR9CColPointRfbbP15CStoredCollPoly", &CCollision__ProcessVerticalLine_hook, &CCollision__ProcessVerticalLine);

    CHook::InlineHook("_ZN19CUpsideDownCarCheck15IsCarUpsideDownEPK8CVehicle", &CUpsideDownCarCheck__IsCarUpsideDown_hook, &CUpsideDownCarCheck__IsCarUpsideDown);

    CHook::InlineHook("_ZN16CTaskSimpleGetUp10ProcessPedEP4CPed", &CTaskSimpleGetUp__ProcessPed_hook, &CTaskSimpleGetUp__ProcessPed); // CTaskSimpleGetUp::ProcessPed
    CHook::InlineHook("_ZN7CObject6RenderEv", &CObject_Render_hook, & CObject_Render);

    CHook::Redirect("_Z19PlayerIsEnteringCarv", &PlayerIsEnteringCar);
    if(*(uint8_t *)(g_libGTASA + 0x896135))
    {
        CHook::Redirect("_ZNK14TextureListing11GetMipCountEv", &getmip);
    }

    if (!eglGetProcAddress("glAlphaFuncQCOM")) {
        // If "glAlphaFuncQCOM" is not available, try "glAlphaFunc"

        if (eglGetProcAddress("glAlphaFunc")) {
            // If "glAlphaFunc" is found, store the address in the global library
            *((void**)(g_libGTASA + 0x89A1B0)) = (void*)eglGetProcAddress("glAlphaFunc");
        } else {
            // If neither function is available, hook the fallback symbol
            CHook::Redirect("_Z25RQ_Command_rqSetAlphaTestRPc", &RQCommand_rqSetAlphaTest);
        }
    }

    CHook::Redirect("_ZN4CHID12GetInputTypeEv", &GetInputType);

    CHook::InlineHook("_ZN14CAnimBlendNode12FindKeyFrameEf", &CAnimBlendNode__FindKeyFrame_hook, &CAnimBlendNode__FindKeyFrame);
    CHook::InlineHook("_ZN15CClumpModelInfo14GetFrameFromIdEP7RpClumpi", &CClumpModelInfo_GetFrameFromId_hook, &CClumpModelInfo_GetFrameFromId);

    CHook::InlineHook("_ZN13FxEmitterBP_c6RenderEP8RwCamerajfh", &FxEmitterBP_c__Render_hook, &FxEmitterBP_c__Render);
    CHook::InlineHook("_Z23RwResourcesFreeResEntryP10RwResEntry", &RwResourcesFreeResEntry_hook, &RwResourcesFreeResEntry);

    //CHook::InlineHook("_ZN9CRenderer24RenderEverythingBarRoadsEv", &CRenderer_RenderEverythingBarRoads_hook, &CRenderer_RenderEverythingBarRoads);

    ms_fAspectRatio = (float*)(g_libGTASA+0xCC7F00);
    CHook::InlineHook("_ZN4CHud14DrawCrossHairsEv", &DrawCrosshair_hook, &DrawCrosshair);

    // retexture
    CHook::InlineHook("_ZN7CEntity6RenderEv", &CEntity_Render_hook, &CEntity_Render);

    //CHook::InlineHook("_ZN26CAEGlobalWeaponAudioEntity21ServiceAmbientGunFireEv", &TaskEnterVehicleHook, &TaskEnterVehicle);

    CHook::Write(g_libGTASA + 0x5DF790, 0x90000AA9);
    CHook::Write(g_libGTASA + 0x5DF794, 0xBD48D521);

    CHook::InlineHook("_ZN5CDraw6SetFOVEfb", &CDraw__SetFOV_hook, &CDraw__SetFOV);
    Arm64Guards::Install();   // guardas anti-nulo por simbolo (ARM64)
    SleekMove::InstallPoseHook();   // postura do corpo + foot IK (game/sleek_pose.cpp)
    SleekMove::InstallCameraHook(); // camera de ombro + tremor (game/sleek.cpp)

    CHook::InlineHook("_ZN10CStreaming5Init2Ev", &CStreaming__Init2_hook, &CStreaming__Init2);


    HookCPad();
}
