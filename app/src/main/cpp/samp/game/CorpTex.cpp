// CorpTex.cpp - aparencia por jogador: corporacao (roupas), rosto, tom de pele e cabelo. Ver CorpTex.h
//
// POR QUE TROCAR NO RENDER (e nao no molde do modelo):
//   Os 76 (Corp) / 96 (Normal) materiais do DFF pertencem a geometria compartilhada pelo molde do modelo e por todos os
//   clones (RpClumpClone so referencia a geometria). Trocar a textura "de verdade" mudaria TODOS os peds
//   do modelo. Entao, em CEntity::Render do ped escolhido, pomos as texturas nos materiais (atribuicao
//   direta do ponteiro, sem mexer em refcount), o jogo desenha, e devolvemos a original logo depois.
//   Nossas texturas ficam vivas (1 ref nossa) enquanto houver ped usando.
//
// MAPEAMENTO MATERIAL -> NOME
//   O DFF so guarda nomes; quando a textura nao existe no texdb, o GetTexture_hook devolve "male01" (invisivel),
//   entao o nome em runtime pode ser "male01" e nao serve de chave. A chave e o nome gravado no DFF
//   (DffPreflight::Info::materialsList[i].texture), pelo INDICE do material. Rosto/cabelo/pele/ocultar
//   so funcionam nesse modo; se a contagem do motor diferir da do DFF, so a corp (por nome) e aplicada.
//
// MODELOS (corpo MALE do pack): 7 = male normal (aparencia + roupas pack), 271 = male_police.dff (pecas fantasy_m_cop_* + a
//   MESMA aparencia: rosto, tom de pele e cabelo vem do mesmo Look, entao o policial tem o corpo do 7 e so troca de roupa).
//   Os body.* / hair / head do male_police.dff tem os mesmos nomes e a mesma geometria dos do skin.dff (conferido).
//   Texturas: textures/272/... OU direto da pasta pack/ (ver CorpTexMap.h); corps tambem em pack/corp/<nome>/.
//
// O QUE CADA OPCAO FAZ (tudo e "mostrar a escolhida com o PNG certo, ocultar as outras com a male01")
//   corp  : pecas fantasy_f_cop_* com PNG em textures/272/<corp>/ recebem o PNG; as sem PNG ficam ocultas.
//           Sem corp escolhida, as pecas nao sao tocadas.
//   rosto : body.head1-5 sao a MESMA malha; mostra body.head1 com rosto/<tom>/<variante>.png, oculta head2-5.
//   pele  : o tom vale para torso/bracos/ombros/maos (pele/torso), pernas (pele/leg) e pes (pele/feet). Regiao do
//           corpo totalmente coberta por uma peca visivel e ocultada (evita z-fight); parcial fica com pele.
//   cabelo: fantasy_f_hair<estilo> com cabelo/<estilo>/<cor>.png; os outros 4 estilos ocultos.
//
// LIMITES CONHECIDOS (confirmar em jogo, ver log [CORPTEX]):
//   * Se CPed::Render nao chamar CEntity::Render, o hook nao e atingido; o Process loga um AVISO apos 5 s.
//   * Ped desenhado pela lista de alfa (fade de distancia) nao passa por CEntity::Render.
#include "CorpTex.h"
#include "SkinTexDb.h"
#include "LookSlots.h"       // visual por slots (RPC 232): parse + plano de materiais + cobertura (puro, testado no host)
#include "CorpTexMap.h"     // mapa pack/ <-> aparencia (rosto, cabelo, pele, roupa) do corpo male; testado no host

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../main.h"
#include "../vendor/armhook/patch.h"
#include "game.h"
#include "RW/RenderWare.h"
#include "Entity/CEntityGTA.h"
#include "SkinImageUtil.h"
#include "DffPreflight.h"
#include "CustomSkinStream.h"
#include "../vendor/stb/stb_image.h"      // a implementacao esta em sprite2d.cpp
#include "../net/netgame.h"
#include "playerped.h"
#include "Textures/TextureDatabaseRuntime.h"   // banco de texturas do jogo ("male01" = invisivel)
#include "../vendor/raknet/SAMP/SAMPRPC.h"

extern CNetGame* pNetGame;

namespace CorpTex {

int RPC_CorpSlots = 232;              // maximo_look.inc: snapshot dos slots do /skin7 (servidor -> cliente)
int RPC_CorpTex = 231;                 // TODO validar (ver .h). AnimSync usa 230, IdCard 202.
std::atomic<int> g_active{0};

namespace {

constexpr int      kCorpModel      = 271;    // hospeda o male_police.dff (skin271.dff): pecas fantasy_m_cop_*
constexpr int      kNormalModel    = 7;      // hospeda o DFF male normal (skin.dff): rosto, cabelo, tom de pele e roupas do pack
constexpr int      kFemCorpModel   = 272;    // hospeda o female_police.dff (skin272.dff): pecas fantasy_f_cop_*  (teste: /corp272)
constexpr int      kFemModel       = 9;      // hospeda o female.dff (skin9.dff): FemininaNormal (base feminina propria, texturas 9/... do banco)
bool IsFemModel(int m)  { return m == kFemModel || m == kFemCorpModel; }
bool IsHostModel(int m) { return m == kCorpModel || m == kNormalModel || m == kFemCorpModel || m == kFemModel; }
bool IsCopModel(int m)  { return m == kCorpModel || m == kFemCorpModel; }                // modelos policiais (corp + oculta o resto)
const char* PiecePrefixFor(int m) { return m == kFemCorpModel ? "fantasy_f_cop_" : "fantasy_m_cop_"; }
// pasta das corps no banco texdb/skins: 271/7 = "corp/<corp>/<peca>" (inalterado); 272 = "272/corp/<corp>/<peca>"
std::string CorpBankDir(int m) { return m == kFemCorpModel ? "272/corp/" : "corp/"; }
constexpr const char* kSkinFolder  = "272";  // textures/<kSkinFolder>/<corp>/  e  textures/<kSkinFolder>/aparencia/...
constexpr const char* kAppFolder   = "aparencia";
constexpr int      kMaxTexSize     = 1024;   // teto de lado no celular (os PNGs de 2048 sao reduzidos)
constexpr int      kMaxMaterials   = 512;
constexpr size_t   kMaxCachedCorps = 3;
constexpr size_t   kMaxAppTex      = 40;     // texturas de rosto/cabelo/pele em cache
constexpr uint64_t kGraveyardMs    = 5000;
constexpr const char* kPiecePrefix = "fantasy_m_cop_";  // pecas de roupa da Corp (policia)
constexpr uintptr_t OFF_GEOM_MATLIST      = 0x28;   // RpGeometry::matList.materials  (igual ao CustomSkin.cpp)
constexpr uintptr_t OFF_GEOM_NUMMATERIALS = 0x30;   // RpGeometry::matList.numMaterials

// opcoes validas (conferidas contra as pastas): variantes de rosto por tom, cores de cabelo por estilo
constexpr int kMaxClothSet = 9;       // pastas de roupa: 1..7 (boot) / 1..6; o limite real e o que existe em disco
using CorpMap::kFaceVariants;          // rostos validos por tom (pack/heads/<tom>/, sem a variante transparente)
using CorpMap::kHairColors;            // cores validas por estilo (pack/hair/<estilo>/)
constexpr const char* kToneNames[7] = {"nenhum", "tom1", "tom2", "tom3", "tom4", "tom5", "tom6"};   // pack/heads/1..6

// caixas (x absoluto maximo, z min, z max) tiradas da geometria do skin.dff; usadas para saber se uma peca cobre uma regiao
struct Box { const char* name; float xabs, zmin, zmax; };
constexpr Box kBodyRegions[] = {   // body.* do male (mesma geometria no skin.dff e no male_police.dff)
    {"body.armleft", 0.49f, 0.05f, 0.37f},
    {"body.armright", 0.50f, 0.05f, 0.37f},
    {"body.feetleft", 0.21f, -0.97f, -0.90f},
    {"body.feetright", 0.21f, -0.97f, -0.90f},
    {"body.legleft1", 0.19f, -0.37f, -0.04f},
    {"body.legleft2", 0.19f, -0.57f, -0.36f},
    {"body.legleft3", 0.21f, -0.81f, -0.54f},
    {"body.legleft4", 0.19f, -0.90f, -0.81f},
    {"body.legleft5", 0.20f, -0.94f, -0.88f},
    {"body.legright1", 0.19f, -0.37f, -0.04f},
    {"body.legright2", 0.19f, -0.57f, -0.36f},
    {"body.legright3", 0.21f, -0.81f, -0.54f},
    {"body.legright4", 0.19f, -0.90f, -0.81f},
    {"body.legright5", 0.20f, -0.94f, -0.88f},
    {"body.shoulderleft", 0.30f, 0.27f, 0.55f},
    {"body.shoulderright", 0.30f, 0.27f, 0.55f},
    {"body.torso1", 0.17f, 0.05f, 0.57f},
    {"body.torso2", 0.13f, 0.45f, 0.59f},
    {"body.torso3", 0.08f, 0.49f, 0.55f}
};
constexpr Box kPieces[] = {   // pecas da policia (male_police.dff)
    {"fantasy_m_cop_belt1", 0.25f, -0.09f, 0.16f},
    {"fantasy_m_cop_boot1", 0.22f, -0.98f, -0.77f},
    {"fantasy_m_cop_boot2", 0.22f, -0.97f, -0.72f},
    {"fantasy_m_cop_hat1", 0.09f, 0.70f, 0.86f},
    {"fantasy_m_cop_hat2", 0.07f, 0.76f, 0.91f},
    {"fantasy_m_cop_hat3", 0.10f, 0.75f, 0.84f},
    {"fantasy_m_cop_pants1", 0.25f, -0.80f, 0.11f},
    {"fantasy_m_cop_short1", 0.22f, -0.44f, 0.11f},
    {"fantasy_m_cop_torso1", 0.20f, -0.03f, 0.59f},
    {"fantasy_m_cop_torso2", 0.33f, -0.07f, 0.59f},
    {"fantasy_m_cop_torso3", 0.33f, 0.07f, 0.62f},
    {"fantasy_m_cop_torso4", 0.55f, 0.00f, 0.64f},
    {"fantasy_m_cop_vest1", 0.20f, 0.11f, 0.60f},
    {"fantasy_m_cop_vest2", 0.20f, 0.15f, 0.59f},
    {"fantasy_m_cop_vest3", 0.22f, 0.08f, 0.62f}
};

constexpr Box kPieces9[] = {   // roupas do male normal (modelo 7)
    {"fantasy_m_boot1", 0.22f, -0.98f, -0.84f},
    {"fantasy_m_boot2", 0.22f, -0.97f, -0.86f},
    {"fantasy_m_boot3", 0.21f, -0.99f, -0.81f},
    {"fantasy_m_boot4", 0.22f, -0.98f, -0.80f},
    {"fantasy_m_pants1", 0.22f, -0.88f, 0.11f},
    {"fantasy_m_pants2", 0.26f, -0.97f, 0.11f},
    {"fantasy_m_pants3", 0.22f, -0.61f, 0.11f},
    {"fantasy_m_pants4", 0.24f, -0.83f, 0.09f},
    {"fantasy_m_short1", 0.22f, -0.44f, 0.11f},
    {"fantasy_m_short2", 0.22f, -0.44f, 0.11f},
    {"fantasy_m_short3", 0.24f, -0.48f, 0.11f},
    {"fantasy_m_slipper1", 0.22f, -0.98f, -0.92f},
    {"fantasy_m_slipper2", 0.23f, -0.98f, -0.90f},
    {"fantasy_m_slipper3", 0.22f, -0.98f, -0.77f},
    {"fantasy_m_torso1", 0.20f, -0.03f, 0.58f},
    {"fantasy_m_torso2", 0.33f, -0.07f, 0.59f},
    {"fantasy_m_torso3", 0.56f, -0.06f, 0.67f},
    {"fantasy_m_torso4", 0.53f, -0.02f, 0.66f},
    {"fantasy_m_underwear", 0.21f, -0.22f, 0.11f}
};

// pecas da Corp visiveis por padrao (as que existem no texdb), usadas quando nenhuma corp foi escolhida
// (male_police.dff: sem corp escolhida nao assumimos nenhuma peca visivel; escolha com /corp <nome>)
constexpr const char* kDefaultVisible[] = {"fantasy_m_cop_boot1", "fantasy_m_cop_pants1", "fantasy_m_cop_torso4"};

// ---- extras FEMININOS (config.lua clothesConfig[9]/clothesManage[9]): sobrancelha, maquiagem, acessorios, tatuagens ----
// categoria k (0..11): 0 sobrancelha | 1 maquiagem | 2 brinco | 3 relogio | 4 mascara | 5 mochila | 6 tat.peito | 7 tat.costas | 8 tat.braco E | 9 tat.braco D | 10 tat.perna E | 11 tat.perna D
// valor 0 = nada; i = item i (1..n) da tabela. mats = materiais do DFF (separados por virgula); na = pecas que impedem a tatuagem (notApply do Lua)
constexpr int kFemExN = 12;
struct FemExtraItem { const char* name; const char* mats; const char* rel; const char* na; };
// GERADO de config.lua (clothesConfig[9] / clothesManage[9]). Nao editar a mao.
static const FemExtraItem kFemEx0[] = { // brow
    {"eyebrown_1", "body.eyebrown1", "9/eyebrown/1", ""},
    {"eyebrown_2", "body.eyebrown1", "9/eyebrown/2", ""},
    {"eyebrown_3", "body.eyebrown1", "9/eyebrown/3", ""},
    {"eyebrown_4", "body.eyebrown1", "9/eyebrown/4", ""},
    {"eyebrown_5", "body.eyebrown1", "9/eyebrown/5", ""},
    {"eyebrown_6", "body.eyebrown1", "9/eyebrown/6", ""},
    {"eyebrown_7", "body.eyebrown1", "9/eyebrown/7", ""},
    {"eyebrown_8", "body.eyebrown1", "9/eyebrown/8", ""},
    {"eyebrown_9", "body.eyebrown1", "9/eyebrown/9", ""},
    {"eyebrown_10", "body.eyebrown1", "9/eyebrown/10", ""},
    {"eyebrown_11", "body.eyebrown1", "9/eyebrown/11", ""},
    {"eyebrown_12", "body.eyebrown1", "9/eyebrown/12", ""},
    {"eyebrown_13", "body.eyebrown1", "9/eyebrown/13", ""},
    {"eyebrown_14", "body.eyebrown1", "9/eyebrown/14", ""},
    {"eyebrown_15", "body.eyebrown1", "9/eyebrown/15", ""},
    {"eyebrown_16", "body.eyebrown1", "9/eyebrown/16", ""},
    {"eyebrown_17", "body.eyebrown1", "9/eyebrown/17", ""},
    {"eyebrown_18", "body.eyebrown1", "9/eyebrown/18", ""},
    {"eyebrown_19", "body.eyebrown1", "9/eyebrown/19", ""},
    {"eyebrown_20", "body.eyebrown1", "9/eyebrown/20", ""},
    {"eyebrown_21", "body.eyebrown1", "9/eyebrown/21", ""},
    {"eyebrown_22", "body.eyebrown1", "9/eyebrown/22", ""},
    {"eyebrown_23", "body.eyebrown1", "9/eyebrown/23", ""},
};
static const FemExtraItem kFemEx1[] = { // makeup
    {"makeup_1", "body.makeup1", "9/makeup/1", ""},
    {"makeup_2", "body.makeup1", "9/makeup/2", ""},
    {"makeup_3", "body.makeup1", "9/makeup/3", ""},
    {"makeup_4", "body.makeup1", "9/makeup/4", ""},
    {"makeup_5", "body.makeup1", "9/makeup/5", ""},
    {"makeup_6", "body.makeup1", "9/makeup/6", ""},
    {"makeup_7", "body.makeup1", "9/makeup/7", ""},
    {"makeup_8", "body.makeup1", "9/makeup/8", ""},
    {"makeup_9", "body.makeup1", "9/makeup/9", ""},
    {"makeup_10", "body.makeup1", "9/makeup/10", ""},
};
static const FemExtraItem kFemEx2[] = { // ear
    {"ear_1", "fantasy_f_ear1", "9/ear/1/1", ""},
    {"ear_2", "fantasy_f_ear1", "9/ear/1/2", ""},
    {"ear_3", "fantasy_f_ear1", "9/ear/1/3", ""},
    {"ear_4", "fantasy_f_ear2", "9/ear/2/1", ""},
    {"ear_5", "fantasy_f_ear2", "9/ear/2/2", ""},
    {"ear_6", "fantasy_f_ear2", "9/ear/2/3", ""},
    {"ear_7", "fantasy_f_ear2", "9/ear/2/4", ""},
    {"ear_8", "fantasy_f_ear3", "9/ear/3/1", ""},
    {"ear_9", "fantasy_f_ear4", "9/ear/4/1", ""},
    {"ear_10", "fantasy_f_ear4", "9/ear/4/2", ""},
    {"ear_11", "fantasy_f_ear4", "9/ear/4/3", ""},
};
static const FemExtraItem kFemEx3[] = { // clock
    {"clock_1", "fantasy_f_clock1", "clock/1/1", ""},
    {"clock_2", "fantasy_f_clock1", "clock/1/2", ""},
    {"clock_3", "fantasy_f_clock1", "clock/1/3", ""},
    {"clock_4", "fantasy_f_clock1", "clock/1/4", ""},
    {"clock_5", "fantasy_f_clock2", "clock/2/1", ""},
    {"clock_6", "fantasy_f_clock2", "clock/2/2", ""},
    {"clock_7", "fantasy_f_clock2", "clock/2/3", ""},
    {"clock_8", "fantasy_f_clock2", "clock/2/4", ""},
    {"clock_9", "fantasy_f_clock2", "clock/2/5", ""},
    {"clock_10", "fantasy_f_clock2", "clock/2/6", ""},
};
static const FemExtraItem kFemEx4[] = { // mask
    {"mask_1", "fantasy_f_mask1", "mask/1/1", ""},
    {"mask_2", "fantasy_f_mask1", "mask/1/2", ""},
    {"mask_3", "fantasy_f_mask1", "mask/1/3", ""},
    {"mask_4", "fantasy_f_mask1", "mask/1/4", ""},
    {"mask_5", "fantasy_f_mask1", "mask/1/5", ""},
    {"mask_6", "fantasy_f_mask1", "mask/1/6", ""},
    {"mask_7", "fantasy_f_mask1", "mask/1/7", ""},
    {"mask_8", "fantasy_f_mask1", "mask/1/8", ""},
    {"mask_9", "fantasy_f_mask1", "mask/1/9", ""},
    {"mask_10", "fantasy_f_mask1", "mask/1/10", ""},
    {"mask_11", "fantasy_f_mask1", "mask/1/11", ""},
    {"mask_12", "fantasy_f_mask1", "mask/1/12", ""},
    {"mask_13", "fantasy_f_mask1", "mask/1/13", ""},
    {"mask_14", "fantasy_f_mask1", "mask/1/14", ""},
    {"mask_15", "fantasy_f_mask1", "mask/1/15", ""},
    {"mask_16", "fantasy_f_mask1", "mask/1/16", ""},
    {"mask_17", "fantasy_f_mask1", "mask/1/17", ""},
    {"mask_18", "fantasy_f_mask2", "mask/2/1", ""},
    {"mask_19", "fantasy_f_mask2", "mask/2/2", ""},
    {"mask_20", "fantasy_f_mask2", "mask/2/3", ""},
    {"mask_21", "fantasy_f_mask2", "mask/2/4", ""},
    {"mask_22", "fantasy_f_mask2", "mask/2/5", ""},
    {"mask_23", "fantasy_f_mask2", "mask/2/6", ""},
    {"mask_24", "fantasy_f_mask2", "mask/2/7", ""},
    {"mask_25", "fantasy_f_mask2", "mask/2/8", ""},
    {"mask_26", "fantasy_f_mask2", "mask/2/9", ""},
    {"mask_27", "fantasy_f_mask2", "mask/2/10", ""},
    {"mask_28", "fantasy_f_mask2", "mask/2/11", ""},
    {"mask_29", "fantasy_f_mask2", "mask/2/12", ""},
    {"mask_30", "fantasy_f_mask2", "mask/2/13", ""},
    {"mask_31", "fantasy_f_mask2", "mask/2/14", ""},
    {"mask_32", "fantasy_f_mask2", "mask/2/15", ""},
    {"mask_33", "fantasy_f_mask2", "mask/2/16", ""},
    {"mask_34", "fantasy_f_mask2", "mask/2/17", ""},
    {"mask_35", "fantasy_f_mask2", "mask/2/18", ""},
    {"mask_36", "fantasy_f_mask2", "mask/2/19", ""},
    {"mask_37", "fantasy_f_mask2", "mask/2/20", ""},
};
static const FemExtraItem kFemEx5[] = { // backpack
    {"backpack_1", "fantasy_f_backpack1", "backpack/1/1", ""},
    {"backpack_2", "fantasy_f_backpack1", "backpack/1/2", ""},
    {"backpack_3", "fantasy_f_backpack1", "backpack/1/3", ""},
    {"backpack_4", "fantasy_f_backpack1", "backpack/1/4", ""},
    {"backpack_5", "fantasy_f_backpack1", "backpack/1/5", ""},
    {"backpack_6", "fantasy_f_backpack1", "backpack/1/6", ""},
    {"backpack_7", "fantasy_f_backpack1", "backpack/1/7", ""},
    {"backpack_8", "fantasy_f_backpack1", "backpack/1/8", ""},
    {"backpack_9", "fantasy_f_backpack1", "backpack/1/9", ""},
    {"backpack_10", "fantasy_f_backpack1", "backpack/1/10", ""},
    {"backpack_11", "fantasy_f_backpack1", "backpack/1/11", ""},
    {"backpack_12", "fantasy_f_backpack1", "backpack/1/12", ""},
    {"backpack_13", "fantasy_f_backpack1", "backpack/1/13", ""},
    {"backpack_14", "fantasy_f_backpack1", "backpack/1/14", ""},
    {"backpack_15", "fantasy_f_backpack1", "backpack/1/15", ""},
    {"backpack_16", "fantasy_f_backpack1", "backpack/1/16", ""},
    {"backpack_17", "fantasy_f_backpack1", "backpack/1/17", ""},
    {"backpack_18", "fantasy_f_backpack1", "backpack/1/18", ""},
    {"backpack_19", "fantasy_f_backpack1", "backpack/1/19", ""},
    {"backpack_20", "fantasy_f_backpack1", "backpack/1/20", ""},
    {"backpack_21", "fantasy_f_backpack1", "backpack/1/21", ""},
    {"backpack_22", "fantasy_f_backpack1", "backpack/1/22", ""},
    {"backpack_23", "fantasy_f_backpack1", "backpack/1/23", ""},
    {"backpack_24", "fantasy_f_backpack1", "backpack/1/24", ""},
    {"backpack_25", "fantasy_f_backpack1", "backpack/1/25", ""},
    {"backpack_26", "fantasy_f_backpack1", "backpack/1/26", ""},
    {"backpack_27", "fantasy_f_backpack1", "backpack/1/27", ""},
    {"backpack_28", "fantasy_f_backpack1", "backpack/1/28", ""},
    {"travelbag_1", "fantasy_f_backpack2", "backpack/2/1", ""},
    {"travelbag_2", "fantasy_f_backpack2", "backpack/2/2", ""},
    {"travelbag_3", "fantasy_f_backpack2", "backpack/2/3", ""},
    {"travelbag_4", "fantasy_f_backpack2", "backpack/2/4", ""},
    {"travelbag_5", "fantasy_f_backpack2", "backpack/2/5", ""},
    {"travelbag_6", "fantasy_f_backpack2", "backpack/2/6", ""},
    {"travelbag_7", "fantasy_f_backpack2", "backpack/2/7", ""},
    {"travelbag_8", "fantasy_f_backpack2", "backpack/2/8", ""},
    {"travelbag_9", "fantasy_f_backpack2", "backpack/2/9", ""},
    {"travelbag_10", "fantasy_f_backpack2", "backpack/2/10", ""},
    {"travelbag_11", "fantasy_f_backpack2", "backpack/2/11", ""},
    {"travelbag_12", "fantasy_f_backpack2", "backpack/2/12", ""},
    {"travelbag_13", "fantasy_f_backpack2", "backpack/2/13", ""},
    {"travelbag_14", "fantasy_f_backpack2", "backpack/2/14", ""},
    {"travelbag_15", "fantasy_f_backpack2", "backpack/2/15", ""},
    {"travelbag_16", "fantasy_f_backpack2", "backpack/2/16", ""},
    {"travelbag_17", "fantasy_f_backpack2", "backpack/2/17", ""},
    {"travelbag_18", "fantasy_f_backpack2", "backpack/2/18", ""},
    {"travelbag_19", "fantasy_f_backpack2", "backpack/2/19", ""},
    {"travelbag_20", "fantasy_f_backpack2", "backpack/2/20", ""},
    {"travelbag_21", "fantasy_f_backpack2", "backpack/2/21", ""},
    {"travelbag_22", "fantasy_f_backpack2", "backpack/2/22", ""},
    {"travelbag_23", "fantasy_f_backpack2", "backpack/2/23", ""},
    {"travelbag_24", "fantasy_f_backpack2", "backpack/2/24", ""},
    {"travelbag_25", "fantasy_f_backpack2", "backpack/2/25", ""},
    {"travelbag_26", "fantasy_f_backpack2", "backpack/2/26", ""},
    {"travelbag_27", "fantasy_f_backpack2", "backpack/2/27", ""},
    {"travelbag_28", "fantasy_f_backpack2", "backpack/2/28", ""},
    {"travelbag_29", "fantasy_f_backpack2", "backpack/2/29", ""},
    {"travelbag_30", "fantasy_f_backpack2", "backpack/2/30", ""},
    {"travelbag_31", "fantasy_f_backpack2", "backpack/2/31", ""},
    {"travelbag_32", "fantasy_f_backpack2", "backpack/2/32", ""},
    {"travelbag_33", "fantasy_f_backpack2", "backpack/2/33", ""},
    {"travelbag_34", "fantasy_f_backpack2", "backpack/2/34", ""},
    {"travelbag_35", "fantasy_f_backpack2", "backpack/2/35", ""},
    {"travelbag_36", "fantasy_f_backpack2", "backpack/2/36", ""},
    {"travelbag_37", "fantasy_f_backpack2", "backpack/2/37", ""},
    {"travelbag_38", "fantasy_f_backpack2", "backpack/2/38", ""},
    {"travelbag_39", "fantasy_f_backpack2", "backpack/2/39", ""},
    {"lv_backpack_1", "fantasy_f_backpack1", "louisvuitton/backpack/1_1", ""},
    {"lv_travelbag_1", "fantasy_f_backpack2", "louisvuitton/backpack/2_1", ""},
};
static const FemExtraItem kFemEx6[] = { // tattootorsofront
    {"tattootorsofront_1", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/1", "fantasy_f_torso4"},
    {"tattootorsofront_2", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/2", "fantasy_f_torso4"},
    {"tattootorsofront_3", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/3", "fantasy_f_torso4"},
    {"tattootorsofront_4", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/4", "fantasy_f_torso4"},
    {"tattootorsofront_5", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/5", "fantasy_f_torso4"},
    {"tattootorsofront_6", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/6", "fantasy_f_torso4"},
    {"tattootorsofront_7", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/7", "fantasy_f_torso4"},
    {"tattootorsofront_8", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/8", "fantasy_f_torso4"},
    {"tattootorsofront_9", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/9", "fantasy_f_torso4"},
    {"tattootorsofront_10", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/10", "fantasy_f_torso4"},
    {"tattootorsofront_11", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/11", "fantasy_f_torso4"},
    {"tattootorsofront_12", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/12", "fantasy_f_torso4"},
    {"tattootorsofront_13", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/13", "fantasy_f_torso4"},
    {"tattootorsofront_14", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/14", "fantasy_f_torso4"},
    {"tattootorsofront_15", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/15", "fantasy_f_torso4"},
    {"tattootorsofront_16", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/16", "fantasy_f_torso4"},
    {"tattootorsofront_17", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/17", "fantasy_f_torso4"},
    {"tattootorsofront_18", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_bottom/18", "fantasy_f_torso4"},
    {"tattootorsofront_19", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/1", "fantasy_f_torso4"},
    {"tattootorsofront_20", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/2", "fantasy_f_torso4"},
    {"tattootorsofront_21", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/3", "fantasy_f_torso4"},
    {"tattootorsofront_22", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/4", "fantasy_f_torso4"},
    {"tattootorsofront_23", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/5", "fantasy_f_torso4"},
    {"tattootorsofront_24", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/6", "fantasy_f_torso4"},
    {"tattootorsofront_25", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/7", "fantasy_f_torso4"},
    {"tattootorsofront_26", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/8", "fantasy_f_torso4"},
    {"tattootorsofront_27", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/9", "fantasy_f_torso4"},
    {"tattootorsofront_28", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/10", "fantasy_f_torso4"},
    {"tattootorsofront_29", "fantasy_tatto_torso_front,fantasy_tatto_torso_front1,fantasy_tatto_torso_front2,fantasy_tatto_torso_front3", "9/tattoo/torso_chest_top/12", "fantasy_f_torso4"},
};
static const FemExtraItem kFemEx7[] = { // tattootorsoback
    {"tattootorsoback_1", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_top/1", "fantasy_f_torso4"},
    {"tattootorsoback_2", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/2", "fantasy_f_torso4"},
    {"tattootorsoback_3", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/3", "fantasy_f_torso4"},
    {"tattootorsoback_4", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/4", "fantasy_f_torso4"},
    {"tattootorsoback_5", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/5", "fantasy_f_torso4"},
    {"tattootorsoback_6", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/6", "fantasy_f_torso4"},
    {"tattootorsoback_7", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/7", "fantasy_f_torso4"},
    {"tattootorsoback_8", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/8", "fantasy_f_torso4"},
    {"tattootorsoback_9", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/9", "fantasy_f_torso4"},
    {"tattootorsoback_10", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/10", "fantasy_f_torso4"},
    {"tattootorsoback_11", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/11", "fantasy_f_torso4"},
    {"tattootorsoback_12", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/12", "fantasy_f_torso4"},
    {"tattootorsoback_13", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/13", "fantasy_f_torso4"},
    {"tattootorsoback_14", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/14", "fantasy_f_torso4"},
    {"tattootorsoback_15", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/15", "fantasy_f_torso4"},
    {"tattootorsoback_16", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/16", "fantasy_f_torso4"},
    {"tattootorsoback_17", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/17", "fantasy_f_torso4"},
    {"tattootorsoback_18", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/18", "fantasy_f_torso4"},
    {"tattootorsoback_19", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/19", "fantasy_f_torso4"},
    {"tattootorsoback_20", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/20", "fantasy_f_torso4"},
    {"tattootorsoback_21", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/21", "fantasy_f_torso4"},
    {"tattootorsoback_22", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/22", "fantasy_f_torso4"},
    {"tattootorsoback_23", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/23", "fantasy_f_torso4"},
    {"tattootorsoback_24", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/24", "fantasy_f_torso4"},
    {"tattootorsoback_25", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/25", "fantasy_f_torso4"},
    {"tattootorsoback_26", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/26", "fantasy_f_torso4"},
    {"tattootorsoback_27", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/27", "fantasy_f_torso4"},
    {"tattootorsoback_28", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/28", "fantasy_f_torso4"},
    {"tattootorsoback_29", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/29", "fantasy_f_torso4"},
    {"tattootorsoback_30", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/30", "fantasy_f_torso4"},
    {"tattootorsoback_31", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/31", "fantasy_f_torso4"},
    {"tattootorsoback_32", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/32", "fantasy_f_torso4"},
    {"tattootorsoback_33", "fantasy_tatto_torso_back,fantasy_tatto_torso_back1,fantasy_tatto_torso_back2", "9/tattoo/torso_back_bottom/33", "fantasy_f_torso4"},
};
static const FemExtraItem kFemEx8[] = { // tattooarml
    {"tattooarml_1", "fantasy_tatto_arm_l", "tattoo/torso_arm_complete/1", ""},
    {"tattooarml_2", "fantasy_tatto_arm_l", "tattoo/torso_arm_complete/2", ""},
    {"tattooarml_3", "fantasy_tatto_arm_l", "tattoo/torso_arm_complete/3", ""},
    {"tattooarml_4", "fantasy_tatto_arm_l", "tattoo/torso_arm_complete/4", ""},
    {"tattooarml_5", "fantasy_tatto_arm_l", "tattoo/torso_arm_complete/5", ""},
    {"tattooarml_6", "fantasy_tatto_arm_l", "tattoo/torso_arm_complete/6", ""},
    {"tattooarml_7", "fantasy_tatto_arm_l", "tattoo/torso_arm_complete/7", ""},
    {"tattooarml_8", "fantasy_tatto_arm_l", "tattoo/torso_arm_complete/8", ""},
    {"lv_tattooarml_1", "fantasy_tatto_arm_l", "louisvuitton/tattoo/torso_arm_complete_1", ""},
};
static const FemExtraItem kFemEx9[] = { // tattooarmr
    {"tattooarmr_1", "fantasy_tatto_arm_r", "tattoo/torso_arm_complete/1", ""},
    {"tattooarmr_2", "fantasy_tatto_arm_r", "tattoo/torso_arm_complete/2", ""},
    {"tattooarmr_3", "fantasy_tatto_arm_r", "tattoo/torso_arm_complete/3", ""},
    {"tattooarmr_4", "fantasy_tatto_arm_r", "tattoo/torso_arm_complete/4", ""},
    {"tattooarmr_5", "fantasy_tatto_arm_r", "tattoo/torso_arm_complete/5", ""},
    {"tattooarmr_6", "fantasy_tatto_arm_r", "tattoo/torso_arm_complete/6", ""},
    {"tattooarmr_7", "fantasy_tatto_arm_r", "tattoo/torso_arm_complete/7", ""},
    {"tattooarmr_8", "fantasy_tatto_arm_r", "tattoo/torso_arm_complete/8", ""},
    {"lv_tattooarmr_1", "fantasy_tatto_arm_r", "louisvuitton/tattoo/torso_arm_complete_1", ""},
};
static const FemExtraItem kFemEx10[] = { // tattoolegl
    {"tattoolegl_1", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/1", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_2", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/2", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_3", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/3", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_4", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/4", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_5", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/5", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_6", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/6", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_7", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/7", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_8", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/8", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_9", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/9", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_10", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/10", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_11", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/11", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_12", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/12", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_13", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/13", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_14", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/14", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_15", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/15", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_16", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/16", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_17", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/17", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_18", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/18", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_19", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/19", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_20", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/20", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_21", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/21", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_22", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/22", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_23", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/23", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_24", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/24", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_25", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/25", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegl_26", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "tattoo/legs_top/26", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"lv_tattoolegl_1", "fantasy_tatto_leg_l_1,fantasy_tatto_leg_l_2,fantasy_tatto_leg_l_3,fantasy_tatto_leg_l_4,fantasy_tatto_leg_l_5,fantasy_tatto_leg_l_6", "louisvuitton/tattoo/legs_top_1", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
};
static const FemExtraItem kFemEx11[] = { // tattoolegr
    {"tattoolegr_1", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/1", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_2", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/2", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_3", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/3", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_4", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/4", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_5", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/5", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_6", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/6", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_7", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/7", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_8", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/8", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_9", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/9", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_10", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/10", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_11", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/11", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_12", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/12", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_13", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/13", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_14", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/14", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_15", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/15", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_16", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/16", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_17", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/17", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_18", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/18", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_19", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/19", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_20", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/20", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_21", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/21", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_22", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/22", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_23", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/23", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_24", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/24", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_25", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/25", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"tattoolegr_26", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "tattoo/legs_top/26", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
    {"lv_tattoolegr_1", "fantasy_tatto_leg_r_1,fantasy_tatto_leg_r_2,fantasy_tatto_leg_r_3,fantasy_tatto_leg_r_4,fantasy_tatto_leg_r_5,fantasy_tatto_leg_r_6", "louisvuitton/tattoo/legs_top_1", "fantasy_f_pants1,fantasy_f_pants2,fantasy_f_pants4,fantasy_f_pants5"},
};
static const struct { const char* key; const FemExtraItem* it; int n; } kFemEx[] = {
    {"brow", kFemEx0, 23},
    {"makeup", kFemEx1, 10},
    {"ear", kFemEx2, 11},
    {"clock", kFemEx3, 10},
    {"mask", kFemEx4, 37},
    {"backpack", kFemEx5, 69},
    {"tattootorsofront", kFemEx6, 29},
    {"tattootorsoback", kFemEx7, 33},
    {"tattooarml", kFemEx8, 9},
    {"tattooarmr", kFemEx9, 9},
    {"tattoolegl", kFemEx10, 27},
    {"tattoolegr", kFemEx11, 27},
};

struct Look {
    std::string corp;
    uint8_t tone = 0, face = 0, hairStyle = 0, hairColor = 0;
    uint8_t bootSet = 0, bootVar = 0, pantsSet = 0, pantsVar = 0, shirtSet = 0, shirtVar = 0;   // roupas da Normal (pasta + variante)
    uint8_t under = 0;                                                                           // roupa intima: 0 padrao (preto), 1..6 cor, 9 nenhuma
    uint8_t ex[kFemExN] = {};                                                                    // extras femininos (ver kFemEx): so skins 9/272
    // /cop (teste, so local, nao vai pelo RPC): peca da policia (ex. "vest3") -> "off" | "corp:<nome>" | "cop/<tipo>/<pasta>/<n>.png"
    std::vector<std::pair<std::string, std::string>> ov;
    std::vector<LookSlots::St> slots;                                                            // RPC 232 (slots do /skin7); guardado separado da base (231)
    bool synthetic = false;                                                                      // visual PADRAO sintetizado aqui (o servidor ainda nao mandou nada deste jogador)
    bool Active() const { for (uint8_t v : ex) if (v) return true; return !corp.empty() || tone || hairStyle || bootSet || pantsSet || shirtSet || !ov.empty() || !slots.empty(); }
    bool operator==(const Look& o) const {
        return corp == o.corp && tone == o.tone && face == o.face && hairStyle == o.hairStyle && hairColor == o.hairColor &&
               bootSet == o.bootSet && bootVar == o.bootVar && pantsSet == o.pantsSet && pantsVar == o.pantsVar &&
               shirtSet == o.shirtSet && shirtVar == o.shirtVar && under == o.under && std::memcmp(ex, o.ex, sizeof(ex)) == 0 && ov == o.ov && slots == o.slots && synthetic == o.synthetic;
    }
};

// ---- fila RPC/chat -> thread do jogo -------------------------------------------------------
struct Cmd { enum Kind { Set, Clear, Release, Reload, Slots } kind; PLAYERID id; Look look; };
std::mutex       s_qMutex;
std::vector<Cmd> s_q;
Look             s_localLook;          // espelho do seu proprio visual (protegido por s_qMutex): base dos comandos /rosto, /cabelo...

// Espelho do snapshot 232 do JOGADOR LOCAL (autoridade do servidor) para o /provador. Protegido por s_srvMutex.
std::atomic<bool>                   s_localPreview{false};   // prévia do /provador ativa: não aplicar slots do servidor no ped local
bool                                s_localPreviewSeen = false;   // só a thread do jogo (Process)
std::mutex                          s_srvMutex;
std::vector<LocalSlot>              s_srvSlots;
bool                                s_srvHave = false;
uint32_t                            s_srvVer  = 0;

std::mutex  s_infoMutex;
std::string s_info = "nada aplicado (use /corp, /rosto, /cabelo, /pele)";

// ---- so a thread do jogo daqui para baixo --------------------------------------------------
struct Swap  { RpMaterial* mat; RwTexture* repl; RwTexture* saved; };
struct Entry { PLAYERID id; void* ent; RpClump* clump; Look look; std::vector<Swap> swaps; bool swapped; uint32_t renders; };
struct Corp  { std::unordered_map<std::string, RwTexture*> tex; uint64_t lastUse; };
struct Tried { void* ent = nullptr; RpClump* clump = nullptr; Look look; bool valid = false; };
struct AppTex { RwTexture* tex; uint64_t lastUse; };

Look                        s_look[MAX_PLAYERS];     // visual pedido por jogador
Tried                       s_tried[MAX_PLAYERS];    // ultima construcao tentada (nao repete a cada frame)
std::vector<PLAYERID>       s_wantIds;
std::vector<Entry>          s_entries;
std::unordered_map<std::string, Corp>   s_corps;
std::unordered_map<std::string, AppTex> s_appTex;    // chave = caminho relativo a aparencia/ (ex.: rosto/3/5.png)
std::vector<std::pair<RwTexture*, uint64_t>> s_graveyard;
uint32_t                    s_totalRenders = 0;
uint64_t                    s_firstEntryMs = 0;
bool                        s_warnedNoHook = false;

uint64_t NowMs() { timespec ts{}; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u; }

void SetInfo(const std::string& t) { { std::lock_guard<std::mutex> l(s_infoMutex); s_info = t; } FLog("[CORPTEX] %s", t.c_str()); }

std::string TexRoot()      // .../SAMP/skins/textures/
{
    if (!g_pszStorage || !g_pszStorage[0]) return {};
    std::string p(g_pszStorage);
    if (p.back() != '/') p.push_back('/');
    return p + "SAMP/skins/textures/";
}

std::string SkinsDir()     // .../SAMP/skins/
{
    if (!g_pszStorage || !g_pszStorage[0]) return {};
    std::string p(g_pszStorage);
    if (p.back() != '/') p.push_back('/');
    return p + "SAMP/skins/";
}

std::string PackDir()      // .../SAMP/skins/pack/   (as pastas do 7.zip: heads, hair, torso, leg, feet, boot, pants, tshirts, ...)
{
    const std::string d = SkinsDir();
    return d.empty() ? d : d + "pack/";
}

std::string BaseDir()
{
    if (!g_pszStorage || !g_pszStorage[0]) return {};
    std::string p(g_pszStorage);
    if (p.back() != '/') p.push_back('/');
    return p + "SAMP/skins/textures/" + kSkinFolder + "/";
}

// ---- roupas da FemininaNormal: onde ficam os PNGs ------------------------------------------------
// Local novo (MESMA arvore que ja funciona para rosto/pele/cabelo/corp):  textures/272/aparencia/roupa/<tipo>/<pasta>/<variante>.png
// Local antigo (ainda aceito):                                          textures/9/roupa/...
// Escolhe o primeiro que ABRE de verdade (fopen), nao so o que existe (access): no Android um arquivo copiado por
// outro app pode existir e mesmo assim dar "Permission denied" para o jogo.
bool CanOpen(const std::string& p) { FILE* f = std::fopen(p.c_str(), "rb"); if (!f) return false; std::fclose(f); return true; }

std::string ClothPath(const std::string& sub)      // sub = "boot/1/1.png" | "mapa.txt"
{
    const std::string a = BaseDir() + kAppFolder + "/roupa/" + sub;
    const std::string b = TexRoot() + "9/roupa/" + sub;
    if (CanOpen(a)) return a;
    if (CanOpen(b)) return b;
    {   // direto da pasta pack/ (boot/<1-4> + slipper/<1-3>, pants, tshirts): ver CorpTexMap.h
        std::string pr;
        if (CorpMap::PackRelFor("roupa/" + sub, pr)) { const std::string c = PackDir() + pr; if (CanOpen(c)) return c; }
    }
    if (::access(a.c_str(), F_OK) == 0) return a;   // existe mas nao abre: o chamador mostra o erro
    if (::access(b.c_str(), F_OK) == 0) return b;
    return a;
}

// nome de pasta aceito: 1..15 de [a-z0-9_-]  (impede "../" vindo do servidor)
bool ValidName(const std::string& s)
{
    if (s.empty() || s.size() > 15) return false;
    for (char c : s) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    return true;
}

// ajusta o visual a valores validos (vale para o RPC e para os comandos)
// limites FEMININOS (banco 9/heads, 9/hair): rostos por tom e cores por estilo 1..5. O Sanitize abaixo aceita o MAIOR dos dois generos
// (a base chega por RPC sem saber o modelo); o masculino e re-limitado por ClampMale no BuildEntry (comportamento antigo intacto).
constexpr int kFaceVariantsF[7] = { 0, 6, 8, 8, 7, 6, 12 };
constexpr int kHairStylesF = 5;
constexpr int kHairColorsF[6] = { 0, 6, 6, 7, 7, 5 };      // config.lua: hair_1..31 = 6,6,7,7,5 cores por estilo
// GERADO do config.lua (clothesManage[9] e [272].removeParts): peca -> partes do corpo ocultadas quando ela esta vestida
struct FemCover { const char* mat; const char* hide; };
static const FemCover kFemCover[] = {
    {"fantasy_f_boot1", "body.feets,body.feets2"},
    {"fantasy_f_boot2", "body.feets,body.feets2"},
    {"fantasy_f_boot3", "body.feets,body.feets2"},
    {"fantasy_f_boot5", "body.feets,body.legleft5,body.legright5"},
    {"fantasy_f_cop_boot1", "body.feets,body.feets2,body.legleft4,body.legleft5,body.legright4,body.legright5"},
    {"fantasy_f_cop_boot2", "body.feets,body.feets2,body.legleft4,body.legleft5,body.legright4,body.legright5"},
    {"fantasy_f_cop_pants1", "body.legleft1,body.legleft2,body.legleft3,body.legleft6,body.legright1,body.legright2,body.legright3,body.legright6"},
    {"fantasy_f_cop_short1", "body.legleft1,body.legleft2,body.legleft6,body.legright1,body.legright2,body.legright6"},
    {"fantasy_f_cop_torso1", "body.torso2,body.torso3,body.torso4"},
    {"fantasy_f_cop_torso2", "body.shoulderleft,body.shoulderright,body.torso1,body.torso2,body.torso3,body.torso4"},
    {"fantasy_f_cop_torso3", "body.shoulderleft,body.shoulderright,body.torso1,body.torso2,body.torso3,body.torso4"},
    {"fantasy_f_cop_torso4", "body.armleft,body.armright,body.shoulderleft,body.shoulderright,body.torso1,body.torso2,body.torso3,body.torso4"},
    {"fantasy_f_pants1", "body.legleft1,body.legleft2,body.legleft3,body.legleft4,body.legleft6,body.legright1,body.legright2,body.legright3,body.legright4,body.legright6"},
    {"fantasy_f_pants2", "body.legleft1,body.legleft2,body.legleft3,body.legleft4,body.legleft6,body.legright1,body.legright2,body.legright3,body.legright4,body.legright6"},
    {"fantasy_f_pants4", "body.legleft1,body.legleft2,body.legleft3,body.legleft6,body.legright1,body.legright2,body.legright3,body.legright6"},
    {"fantasy_f_pants5", "body.legleft1,body.legleft2,body.legleft3,body.legleft4,body.legright1,body.legright2,body.legright3,body.legright4"},
    {"fantasy_f_slipper1", "body.feets2"},
    {"fantasy_f_slipper2", "body.feets2"},
    {"fantasy_f_slipper3", "body.feets,body.feets2"},
    {"fantasy_f_torso3", "body.torso4"},
    {"fantasy_f_torso4", "body.shoulderleft,body.shoulderright,body.torso1,body.torso2,body.torso3,body.torso4"},
    {"fantasy_f_torso5", "body.armleft,body.armright,body.shoulderleft,body.shoulderright,body.torso1,body.torso2,body.torso3,body.torso4"},
};

// GERADO do config.lua (clothesConfig[9]): variantes de MARCA (louisvuitton, versace) de cada pasta; entram DEPOIS das variantes comuns
struct FemBrand { const char* type; int folder; const char* rel; };
static const FemBrand kFemBrand[] = {
    {"boot", 2, "9/louisvuitton/boot/2_1"},
    {"boot", 2, "9/louisvuitton/boot/2_2"},
    {"boot", 2, "9/versace/boot/2_1"},
    {"boot", 2, "9/versace/boot/2_2"},
    {"boot", 4, "9/louisvuitton/boot/4_1"},
    {"boot", 4, "9/louisvuitton/boot/4_2"},
    {"pants", 1, "9/louisvuitton/pants/1_1"},
    {"tshirts", 1, "9/louisvuitton/tshirts/1_1"},
    {"tshirts", 2, "9/louisvuitton/tshirts/2_1"},
    {"tshirts", 5, "9/louisvuitton/tshirts/5_1"},
    {"tshirts", 5, "9/louisvuitton/tshirts/5_2"},
    {"tshirts", 5, "9/louisvuitton/tshirts/5_3"},
    {"tshirts", 5, "9/versace/tshirts/5_1"},
    {"tshirts", 5, "9/versace/tshirts/5_2"},
    {"tshirts", 5, "9/versace/tshirts/5_3"},
    {"tshirts", 5, "9/versace/tshirts/5_4"},
    {"tshirts", 6, "9/louisvuitton/tshirts/6_1"},
    {"tshirts", 6, "9/louisvuitton/tshirts/6_2"},
    {"tshirts", 6, "9/versace/tshirts/6_1"},
    {"tshirts", 6, "9/versace/tshirts/6_2"},
};

// variantes comuns por pasta do banco (conferidas com config.lua e com o banco): boot 1..7, pants 1..6, tshirts 1..6
int FemBaseN(const char* type, int folder)
{
    static const int kBoot[8]  = {0, 24, 15, 21, 16, 55, 23, 16};
    static const int kPants[7] = {0, 12, 16, 31, 40, 6, 11};
    static const int kShirt[7] = {0, 12, 12, 20, 16, 35, 35};
    if (!std::strcmp(type, "boot"))   return (folder >= 1 && folder <= 7) ? kBoot[folder] : 0;
    if (!std::strcmp(type, "pants"))  return (folder >= 1 && folder <= 6) ? kPants[folder] : 0;
    if (!std::strcmp(type, "tshirts")) return (folder >= 1 && folder <= 6) ? kShirt[folder] : 0;
    return 0;
}
int FemBrandN(const char* type, int folder)
{
    int n = 0; for (const FemBrand& b : kFemBrand) if (b.folder == folder && !std::strcmp(b.type, type)) ++n; return n;
}
// rel do banco da variante `var` (1..comuns, depois as de marca louisvuitton/versace)
std::string FemRel(const char* type, int folder, int var)
{
    const int n = FemBaseN(type, folder);
    if (var >= 1 && var <= n) return std::string("9/") + type + "/" + std::to_string(folder) + "/" + std::to_string(var);
    int k = var - n;
    for (const FemBrand& b : kFemBrand) if (b.folder == folder && !std::strcmp(b.type, type) && --k == 0) return b.rel;
    return std::string();
}

void ClampMale(Look& l)
{
    if (l.tone) {   // rosto 51..50+N = a versao SEM CORTE do rosto N (heads/<tom>/<50+N>)
        const int off = l.face > 50 ? 50 : 0, b = l.face - off;
        if (b > kFaceVariants[l.tone]) l.face = (uint8_t)(kFaceVariants[l.tone] + off);
    }
    if (l.hairStyle > CorpMap::kHairStyles) l.hairStyle = 0;
    if (l.hairStyle) { if (l.hairColor > kHairColors[l.hairStyle]) l.hairColor = (uint8_t)kHairColors[l.hairStyle]; }
    else l.hairColor = 0;
}
void Sanitize(Look& l)
{
    l.corp = SkinImg::Lower(l.corp);
    if (!ValidName(l.corp) || l.corp == kAppFolder) l.corp.clear();
    if (l.tone > 6) l.tone = 0;
    if (l.tone) {
        if (l.face < 1) l.face = 1;
        const int off = l.face > 50 ? 50 : 0;                                    // 51..62 = rosto sem corte (so o masculino; o feminino ignora)
        if (l.face - off > kFaceVariantsF[l.tone]) l.face = (uint8_t)(kFaceVariantsF[l.tone] + off);
    }
    else l.face = 0;
    auto cloth = [](uint8_t& set, uint8_t& var) { if (set > kMaxClothSet) set = 0; if (!set) var = 0; else if (var < 1) var = 1; };
    cloth(l.bootSet, l.bootVar); cloth(l.pantsSet, l.pantsVar); cloth(l.shirtSet, l.shirtVar);
    if (l.under > 6 && l.under != 9) l.under = 0;
    for (int i = 0; i < kFemExN; ++i) if (l.ex[i] > kFemEx[i].n) l.ex[i] = 0;
    if (l.hairStyle > kHairStylesF) l.hairStyle = 0;
    if (l.hairStyle) { if (l.hairColor < 1) l.hairColor = 1; if (l.hairColor > kHairColorsF[l.hairStyle]) l.hairColor = (uint8_t)kHairColorsF[l.hairStyle]; }
    else l.hairColor = 0;
}

// corps: so no banco texdb/skins (rel "corp/<corp>/<peca>"); leitura de PNG removida
bool CorpExists(const std::string& corp, int model = kCorpModel) { return SkinTexDb::Ready() && !SkinTexDb::List(CorpBankDir(model) + corp + "/").empty(); }

std::vector<std::string> ListCorps(int model = kCorpModel)
{
    std::vector<std::string> out;
    for (const std::string& n : SkinTexDb::SubFolders(CorpBankDir(model))) if (ValidName(n.c_str())) out.push_back(n);
    return out;                                   // SubFolders ja vem em ordem
}

CEntityGTA* GetEnt(PLAYERID id)
{
    CPlayerPool* pool = pNetGame ? pNetGame->GetPlayerPool() : nullptr;
    if (!pool) return nullptr;
    CPlayerPed* ped = nullptr;
    if (id == pool->GetLocalPlayerID()) ped = pool->GetLocalPlayer() ? pool->GetLocalPlayer()->GetPlayerPed() : nullptr;
    else if (pool->GetSlotState(id)) { CRemotePlayer* rp = pool->GetAt(id); ped = rp ? rp->GetPlayerPed() : nullptr; }
    return (ped && ped->m_pPed) ? reinterpret_cast<CEntityGTA*>(ped->m_pPed) : nullptr;
}

// ---- RenderWare: materiais do clump (mesma logica do CustomSkin.cpp) -------------------------
// A ORDEM de RpClumpForAllAtomics NAO e a ordem do arquivo (a lista de atomics do RW insere no inicio). Com 1 geometria
// tanto faz; com 2+ (skin.dff com a geometria extra dos cabelos) o indice global ficava deslocado e as texturas/ocultacoes
// caiam no material errado. Ordem estavel e independente do RW: a geometria com MAIS materiais primeiro (o corpo, 89, vem
// antes do cabelo extra, 8), empate = ordem em que o RW entregou.
static void SortGeomsLikeFile(std::vector<RpGeometry*>& geoms)
{
    if (geoms.size() < 2) return;
    auto nmat = [](RpGeometry* g) { return *reinterpret_cast<int32_t*>(reinterpret_cast<uintptr_t>(g) + OFF_GEOM_NUMMATERIALS); };
    std::stable_sort(geoms.begin(), geoms.end(), [&](RpGeometry* a, RpGeometry* b) { return nmat(a) > nmat(b); });
}

RpAtomic* CollectGeomCB(RpAtomic* atomic, void* data)
{
    auto* geoms = static_cast<std::vector<RpGeometry*>*>(data);
    RpGeometry* g = RpAtomicGetGeometry(atomic);
    if (g && std::find(geoms->begin(), geoms->end(), g) == geoms->end()) geoms->push_back(g);
    return atomic;
}

bool CollectMaterials(RpClump* clump, std::vector<RpMaterial*>& out)
{
    out.clear();
    if (!clump) return false;
    std::vector<RpGeometry*> geoms;
    RpClumpForAllAtomics(clump, CollectGeomCB, &geoms);
    SortGeomsLikeFile(geoms);
    for (RpGeometry* g : geoms) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(g);
        RpMaterial** arr = *reinterpret_cast<RpMaterial***>(base + OFF_GEOM_MATLIST);
        const int n = *reinterpret_cast<int32_t*>(base + OFF_GEOM_NUMMATERIALS);
        if (!arr || n < 0 || n > kMaxMaterials) return false;
        for (int i = 0; i < n; ++i) out.push_back(arr[i]);
    }
    return !out.empty();
}

// RGBA 8-bit -> RwTexture (mesmos ajustes do CustomSkin::CreateTextureRgba: pot, sem mipmap, linear, WRAP)
RwTexture* CreateTextureRgba(const uint8_t* px, int w, int h, const char* name)
{
    if (!px || w <= 0 || h <= 0) return nullptr;
    std::vector<uint8_t> scaled;
    const int tw = SkinImg::PotFor(w, kMaxTexSize), th = SkinImg::PotFor(h, kMaxTexSize);
    const uint8_t* src = px;
    if (tw != w || th != h) {
        if (!SkinImg::ResizeRgba(px, w, h, tw, th, scaled)) return nullptr;
        src = scaled.data();
    }
    RwImage* image = RwImageCreate(tw, th, 32);
    if (!image) return nullptr;
    if (!RwImageAllocatePixels(image)) { RwImageDestroy(image); return nullptr; }
    for (int y = 0; y < th; ++y) std::memcpy(image->cpPixels + (size_t)y * image->stride, src + (size_t)y * tw * 4, (size_t)tw * 4);

    int rw = tw, rh = th, rd = 32, rf = 0;
    RwImageFindRasterFormat(image, rwRASTERTYPETEXTURE, &rw, &rh, &rd, &rf);
    rf &= ~(rwRASTERFORMATMIPMAP | rwRASTERFORMATAUTOMIPMAP);
    if (rf & (rwRASTERFORMATPAL8 | rwRASTERFORMATPAL4)) {
        rf &= ~(rwRASTERFORMATPAL8 | rwRASTERFORMATPAL4 | rwRASTERFORMATPIXELFORMATMASK);
        rf |= rwRASTERFORMAT8888; rd = 32;
    }
    if ((rf & rwRASTERFORMATPIXELFORMATMASK) == 0) rf |= rwRASTERFORMAT8888;

    RwRaster* raster = RwRasterCreate(rw, rh, rd, rf);
    if (!raster) { RwImageDestroy(image); return nullptr; }
    if (!RwRasterSetFromImage(raster, image)) { if (RwRasterDestroy) RwRasterDestroy(raster); RwImageDestroy(image); return nullptr; }
    RwImageDestroy(image);

    RwTexture* tex = RwTextureCreate(raster);
    if (!tex) { if (RwRasterDestroy) RwRasterDestroy(raster); return nullptr; }
    RwTextureSetName(tex, name ? name : "corp");
    RwTextureSetFilterMode(tex, rwFILTERLINEAR);
    RwTextureSetAddressing(tex, rwTEXTUREADDRESSWRAP);
    return tex;
}

RwTexture* LoadPng(const std::string& path, const std::string& name)
{
    int w = 0, h = 0, ch = 0;
    unsigned char* px = stbi_load(path.c_str(), &w, &h, &ch, 4);
    if (!px) { FLog("[CORPTEX] AVISO: %s: %s", path.c_str(), stbi_failure_reason()); return nullptr; }
    RwTexture* t = CreateTextureRgba(px, w, h, name.c_str());
    stbi_image_free(px);
    if (!t) FLog("[CORPTEX] AVISO: %s: falha ao criar RwTexture", path.c_str());
    return t;
}

// ---- cache de corps (carrega a pasta inteira: sao poucas pecas) --------------------------------
Corp* EnsureCorp(const std::string& corpName, int model = kCorpModel)
{
    const std::string corp = corpName;
    const std::string ckey = model == kFemCorpModel ? "f:" + corpName : corpName;     // 272 tem cache proprio (mesmo nome de corp, pecas diferentes)
    auto it = s_corps.find(ckey);
    if (it != s_corps.end()) { it->second.lastUse = NowMs(); return &it->second; }

    const std::vector<std::string> rels = SkinTexDb::List(CorpBankDir(model) + corp + "/");
    if (rels.empty()) { SetInfo("corp '" + corp + "': nao existe no banco texdb/skins"); return nullptr; }

    Corp c; c.lastUse = NowMs();
    for (const std::string& rel : rels)                // chave = nome da peca em minusculas (sem pasta)
        if (RwTexture* t = SkinTexDb::Texture(rel)) c.tex[rel.substr(rel.rfind('/') + 1)] = t;
    if (c.tex.empty()) { SetInfo("corp '" + corp + "': nenhuma textura pode ser carregada"); return nullptr; }
    FLog("[CORPTEX] corp '%s' carregada do banco: %zu/%zu textura(s)", corp.c_str(), c.tex.size(), rels.size());
    return &(s_corps[ckey] = std::move(c));
}

// rel do pack sem a extensao de imagem ("heads/1/2.png" -> "heads/1/2"): chave do banco texdb/skins
static std::string DbKey(std::string rel)
{
    for (const char* e : { ".png", ".PNG", ".jpg", ".jpeg" })
    {
        const size_t n = std::strlen(e);
        if (rel.size() > n && rel.compare(rel.size() - n, n, e) == 0) { rel.resize(rel.size() - n); break; }
    }
    return rel;
}

// ---- cache de texturas de aparencia (1 PNG por vez, sob demanda) -------------------------------
RwTexture* GetAppTex(const std::string& rel)
{
    auto it = s_appTex.find(rel);
    if (it != s_appTex.end()) { it->second.lastUse = NowMs(); return it->second.tex; }
    // so o banco binario texdb/skins (leitura de PNG removida)
    std::string pr;
    RwTexture* t = nullptr;
    if (SkinTexDb::Ready() && CorpMap::PackRelFor(rel, pr)) t = SkinTexDb::TextureOrFallback(DbKey(pr));
    if (!t) FLog("[CORPTEX] AVISO: textura de aparencia '%s' nao existe no banco texdb/skins", rel.c_str());
    s_appTex[rel] = AppTex{t, NowMs()};                // guarda tambem a falha (nao tenta de novo a cada frame)
    return t;
}

// ---- texturas dos SLOTS (RPC 232) ---------------------------------------------------------------
// variante do pack: pack/<pasta>/<n>.png (mesmo arquivo que o /skin7 slot usa). Falha tambem fica em cache.
RwTexture* GetSlotPackTex(const std::string& rel)
{
    const std::string key = "slot/" + rel;
    auto it = s_appTex.find(key);
    if (it != s_appTex.end()) { it->second.lastUse = NowMs(); return it->second.tex; }
    RwTexture* t = SkinTexDb::TextureOrFallback(DbKey(rel));     // so o banco texdb/skins; ausente -> variante proxima, nunca crasha
    if (!t) FLog("[CORPTEX] AVISO: slot: '%s' nao existe no banco texdb/skins (o slot fica como esta)", rel.c_str());
    s_appTex[key] = AppTex{t, NowMs()};
    return t;
}

// estado 1 (textura original): textures/<NomeDaTextura>.png (o mesmo PNG que o /skin7 apply poe no molde). Sem PNG: nao toca.
RwTexture* GetSlotOrigTex(const std::string& mat)
{
    const std::string key = "slotorig/" + mat;
    auto it = s_appTex.find(key);
    if (it != s_appTex.end()) { it->second.lastUse = NowMs(); return it->second.tex; }
    static std::map<std::string, std::string> idx; static bool done = false;
    if (!done) { done = true; for (const auto& kv : SkinImg::IndexPngDir(TexRoot())) idx[kv.first] = kv.second; }
    const auto f = idx.find(mat);
    RwTexture* t = f != idx.end() ? LoadPng(f->second, key) : nullptr;
    s_appTex[key] = AppTex{t, NowMs()};
    return t;
}

// cor lisa para a roupa intima (fantasy_m_underwear: cor lisa, sem PNG)
RwTexture* GetSolidTex(int idx)
{
    static const uint8_t kCol[7][3] = {{20, 20, 20}, {20, 20, 20}, {235, 235, 235}, {190, 30, 40}, {30, 60, 170}, {230, 120, 170}, {120, 120, 120}};
    if (idx < 1 || idx > 6) idx = 1;
    const std::string key = "solid/" + std::to_string(idx);
    auto it = s_appTex.find(key);
    if (it != s_appTex.end()) { it->second.lastUse = NowMs(); return it->second.tex; }
    std::vector<uint8_t> px(16 * 16 * 4);
    for (size_t i = 0; i < 16 * 16; ++i) { px[i * 4] = kCol[idx][0]; px[i * 4 + 1] = kCol[idx][1]; px[i * 4 + 2] = kCol[idx][2]; px[i * 4 + 3] = 255; }
    RwTexture* t = CreateTextureRgba(px.data(), 16, 16, key.c_str());
    s_appTex[key] = AppTex{t, NowMs()};
    return t;
}

// textura transparente propria (RGBA alfa 0), criada uma vez e guardada no cache; substitui o male01 do jogo
RwTexture* GetHiddenTex()
{
    const std::string key = "hidden/own";
    auto it = s_appTex.find(key);
    if (it != s_appTex.end()) { it->second.lastUse = NowMs(); return it->second.tex; }
    uint8_t px[4 * 4 * 4];
    for (int i = 0; i < 16; ++i) { px[i * 4] = 255; px[i * 4 + 1] = 0; px[i * 4 + 2] = 255; px[i * 4 + 3] = 0; }
    RwTexture* t = CreateTextureRgba(px, 4, 4, "corp_hidden");
    s_appTex[key] = AppTex{t, NowMs()};
    return t;
}

// ---- mapa pasta -> material(is) das roupas da Normal (editavel em textures/9/roupa/mapa.txt) ---------------
// formato do arquivo, uma linha por pasta:   tipo pasta material[,material...]     (# comentario)
//   ex.:  tshirts 2 fantasy_m_torso2       boot 4 fantasy_m_boot4
struct ClothMap { std::string tipo; int pasta; std::vector<std::string> mats; };
std::vector<ClothMap> s_clothMap;
bool s_clothMapLoaded = false;

constexpr const char* kDefaultClothMap[][3] = {      // male: nomes do DFF; pastas conforme CorpTexMap.h (5-7 de boot = chinelos; 5-7 de pants = bermudas: HIPOTESE)
    {"boot", "1", "fantasy_m_boot1"},   {"boot", "2", "fantasy_m_boot2"},   {"boot", "3", "fantasy_m_boot3"},   {"boot", "4", "fantasy_m_boot4"},
    {"boot", "5", "fantasy_m_slipper1"}, {"boot", "6", "fantasy_m_slipper2"}, {"boot", "7", "fantasy_m_slipper3"},
    {"pants", "1", "fantasy_m_pants1"}, {"pants", "2", "fantasy_m_pants2"}, {"pants", "3", "fantasy_m_pants3"}, {"pants", "4", "fantasy_m_pants4"},
    {"pants", "5", "fantasy_m_short1"}, {"pants", "6", "fantasy_m_short2"}, {"pants", "7", "fantasy_m_short3"},
    {"tshirts", "1", "fantasy_m_torso1"}, {"tshirts", "2", "fantasy_m_torso2"}, {"tshirts", "3", "fantasy_m_torso3"}, {"tshirts", "4", "fantasy_m_torso4"},
};

void SetClothMap(const std::string& tipo, int pasta, const std::vector<std::string>& mats)
{
    for (ClothMap& c : s_clothMap) if (c.tipo == tipo && c.pasta == pasta) { c.mats = mats; return; }
    s_clothMap.push_back({tipo, pasta, mats});
}

void LoadClothMap()
{
    s_clothMap.clear();
    for (const auto& d : kDefaultClothMap) SetClothMap(d[0], std::atoi(d[1]), {d[2]});
    int overridden = 0;
    const std::string path = ClothPath("mapa.txt");
    if (FILE* f = std::fopen(path.c_str(), "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            std::string l = line;
            const size_t hash = l.find('#'); if (hash != std::string::npos) l.erase(hash);
            char tipo[16] = {}, mats[200] = {}; int pasta = 0;
            if (std::sscanf(l.c_str(), "%15s %d %199s", tipo, &pasta, mats) != 3) continue;
            std::vector<std::string> v; std::string cur;
            for (char* c = mats;; ++c) { if (*c == ',' || *c == 0) { if (!cur.empty()) v.push_back(SkinImg::Lower(cur)); cur.clear(); if (!*c) break; } else cur.push_back(*c); }
            const std::string t = SkinImg::Lower(tipo);
            if ((t == "boot" || t == "pants" || t == "tshirts") && pasta > 0 && !v.empty()) { SetClothMap(t, pasta, v); ++overridden; }
        }
        std::fclose(f);
    }
    s_clothMapLoaded = true;
    FLog("[CORPTEX] mapa de roupas: %zu pasta(s) (%d vindas de %s)", s_clothMap.size(), overridden, path.c_str());
}

const std::vector<std::string>* ClothMats(const char* tipo, int pasta)
{
    if (!s_clothMapLoaded) LoadClothMap();
    for (const ClothMap& c : s_clothMap) if (c.tipo == tipo && c.pasta == pasta) return &c.mats;
    return nullptr;
}

bool LookUsesCorp(const Look& l, const std::string& corp)
{
    if (l.corp == corp) return true;
    for (const auto& o : l.ov) if (o.second == "corp:" + corp) return true;
    return false;
}

bool CorpInUse(const std::string& corp)
{
    for (const Entry& e : s_entries) if (LookUsesCorp(e.look, corp)) return true;
    for (PLAYERID id : s_wantIds) if (LookUsesCorp(s_look[id], corp)) return true;
    return false;
}

void EvictCaches()
{
    while (s_corps.size() > kMaxCachedCorps) {
        auto victim = s_corps.end();
        for (auto it = s_corps.begin(); it != s_corps.end(); ++it)
            if (!CorpInUse(it->first) && (victim == s_corps.end() || it->second.lastUse < victim->second.lastUse)) victim = it;
        if (victim == s_corps.end()) break;
        for (auto& kv : victim->second.tex) s_graveyard.emplace_back(kv.second, NowMs());   // o render pode ainda usar o raster
        FLog("[CORPTEX] corp '%s' descarregada do cache", victim->first.c_str());
        s_corps.erase(victim);
    }
    if (s_appTex.size() > kMaxAppTex) {
        std::unordered_set<RwTexture*> inUse;
        for (const Entry& e : s_entries) for (const Swap& s : e.swaps) inUse.insert(s.repl);
        std::vector<std::pair<uint64_t, std::string>> order;
        for (auto& kv : s_appTex) if (!kv.second.tex || !inUse.count(kv.second.tex)) order.emplace_back(kv.second.lastUse, kv.first);
        std::sort(order.begin(), order.end());
        for (size_t i = 0; i < order.size() && s_appTex.size() > kMaxAppTex; ++i) {
            auto it = s_appTex.find(order[i].second);
            if (it->second.tex) s_graveyard.emplace_back(it->second.tex, NowMs());
            s_appTex.erase(it);
        }
    }
}

// ---- estado por jogador ----------------------------------------------------------------------
Entry* FindEntry(PLAYERID id) { for (Entry& e : s_entries) if (e.id == id) return &e; return nullptr; }

void DropEntry(PLAYERID id)
{
    for (size_t i = 0; i < s_entries.size(); ++i)
        if (s_entries[i].id == id) { s_entries.erase(s_entries.begin() + (long)i); break; }
    g_active.store((int)s_entries.size());
}

bool PieceCovers(const Box& p, const Box& r)
{
    if (SkinSlots::PieceNeverCovers(p.name, r.name)) return false;      // tenis de cano baixo (boot1/boot3) deixam pe/tornozelo a mostra
    constexpr float tol = 0.03f;
    return p.zmin <= r.zmin + tol && p.zmax >= r.zmax - tol && p.xabs >= r.xabs - tol;
}

const Box* FindPiece(const std::string& key)
{
    for (const Box& b : kPieces) if (key == b.name) return &b;
    for (const Box& b : kPieces9) if (key == b.name) return &b;
    return nullptr;
}

void BuildEntry(PLAYERID id, CEntityGTA* e, const Look& lookIn)
{
    Look look = lookIn;                                  // copia: o masculino e re-limitado (ClampMale), o feminino usa os limites largos
    if (!IsFemModel((int)e->GetModelId())) ClampMale(look);
    std::vector<RpMaterial*> mats;
    if (!CollectMaterials(e->m_pRwClump, mats)) { SetInfo("jogador " + std::to_string(id) + ": clump sem materiais legiveis"); return; }

    const int model = (int)e->GetModelId();
    const DffPreflight::Info* info = CustomSkinStream::GetInfo(model);
    const bool byIndex = info && info->materialsList.size() == mats.size();
    if (!byIndex) FLog("[CORPTEX] AVISO: modelo %d: motor tem %zu materiais, DFF %zu: modo nome (so a corp, sem ocultar/rosto/cabelo/pele)",
                       model, mats.size(), info ? info->materialsList.size() : (size_t)0);

    // Os DFFs femininos (skin9.dff / skin272.dff) usam nomes de textura PROPRIOS ("fbody.*", "fantasy_ftatto_*") para nunca casar por nome com
    // as texturas/PNGs/banco do masculino ("body.*", "fantasy_tatto_*"). Aqui o nome volta ao canonico so para as tabelas internas
    // (cobertura, tatuagens, rosto...): o resto do codigo continua igual. DFF antigo (sem prefixo) passa sem mudar.
    const bool femDff = IsFemModel(model);
    auto canon = [femDff](std::string k) -> std::string {
        if (!femDff) return k;
        if (k.compare(0, 6, "fbody.") == 0) return "body." + k.substr(6);
        if (k.compare(0, 15, "fantasy_ftatto_") == 0) return "fantasy_tatto_" + k.substr(15);
        return k;
    };
    std::vector<std::string> keys(mats.size());
    for (size_t i = 0; i < mats.size(); ++i) {
        if (byIndex) keys[i] = canon(SkinImg::Lower(info->materialsList[i].texture));
        else if (mats[i] && mats[i]->texture) keys[i] = canon(SkinImg::Lower(std::string(mats[i]->texture->name, strnlen(mats[i]->texture->name, 32))));
    }

    RwTexture* hideTex = byIndex ? GetHiddenTex() : nullptr;      // transparente PROPRIA (nunca o male01 do jogo)
    if (byIndex && !hideTex) FLog("[CORPTEX] AVISO: nao consegui criar a textura transparente: nada sera ocultado");

    std::unordered_map<std::string, RwTexture*> over;   // nome do DFF (minusculo) -> textura a usar
    std::vector<const Box*> visible;                    // pecas da Corp visiveis (para a regra de cobertura)
    int nCorp = 0, nHidden = 0, nApp = 0;

    // 1) corporacao
    Corp* c = nullptr;
    // Vale para os dois modelos: no 271 (policia) as pecas fantasy_m_cop_*; no 7 (normal) qualquer peca pelo NOME do material
    // (fantasy_m_torso2.png, fantasy_m_pants1.png ...) dentro de textures/272/<pasta>/ ou pack/corp/<pasta>/  ->  /corp <pasta>
    if (!look.corp.empty() && model != kFemModel) { c = EnsureCorp(look.corp, model); if (!c) FLog("[CORPTEX] corp '%s' indisponivel: ignorada", look.corp.c_str()); }
    const bool copMode = c != nullptr || !look.ov.empty();   // corp escolhida OU pecas trocadas por /cop: peca sem PNG fica oculta
    // CORRECAO (skin 271 branca): sem corp escolhida o DFF so tem NOMES (fantasy_m_cop_*) e o texdb do jogo nao tem essas texturas;
    // textura NULL = peca BRANCA. Entao o 271 sem corp usa uma corp PADRAO do banco texdb/skins (base > policia > primeira que existir)
    // nas pecas padrao (kDefaultVisible) e OCULTA as demais pecas da policia (nunca ficam brancas).
    Corp* dc = nullptr;
    const char* pfx = PiecePrefixFor(model);
    if (!copMode && byIndex && IsCopModel(model)) {
        for (const char* nm : {"base", "policia", "padrao"}) { if (CorpExists(nm, model)) { dc = EnsureCorp(nm, model); if (dc) break; } }
        if (!dc) for (const std::string& n : ListCorps(model)) { dc = EnsureCorp(n, model); if (dc) break; }
        FLog("[CORPTEX] jogador %d modelo 271 sem corp: corp padrao %s", (int)id, dc ? "carregada do banco" : "INDISPONIVEL (pecas da policia ficam ocultas; instale o banco texdb/skins)");
    }
    for (size_t i = 0; i < mats.size(); ++i) {
        const std::string& k = keys[i];
        if (k.empty() || !mats[i]) continue;
        if (copMode) {
            if (c) {
                auto it = c->tex.find(k);
                if (it != c->tex.end()) { over[k] = it->second; ++nCorp; if (const Box* b = FindPiece(k)) visible.push_back(b); continue; }
            }
            if (hideTex && byIndex && k.compare(0, std::strlen(pfx), pfx) == 0) { over[k] = hideTex; ++nHidden; }
        } else if (byIndex && IsCopModel(model)) {   // sem corp (ou corp indisponivel): corp padrao nas pecas padrao; o resto oculto
            bool isDef = false;
            for (const char* d : kDefaultVisible) if (k == d) isDef = true;
            if (isDef && dc) {
                auto it = dc->tex.find(k);
                if (it != dc->tex.end()) { over[k] = it->second; ++nCorp; if (const Box* b = FindPiece(k)) visible.push_back(b); continue; }
            }
            if (hideTex && k.compare(0, std::strlen(pfx), pfx) == 0) { over[k] = hideTex; ++nHidden; }
        }
    }

    // 1a) /cop: troca por peca (teste). off | corp:<nome> (PNG da peca nessa corp) | cop/<tipo>/<pasta>/<n>.png (pecas base em pack/271)
    for (const auto& ovp : look.ov) {
        const std::string key = std::string(pfx) + ovp.first;
        visible.erase(std::remove_if(visible.begin(), visible.end(), [&](const Box* b) { return key == b->name; }), visible.end());
        if (ovp.second == "off") { if (hideTex) { over[key] = hideTex; ++nHidden; } continue; }
        RwTexture* t = nullptr;
        if (ovp.second.compare(0, 5, "corp:") == 0) {
            if (Corp* oc = EnsureCorp(ovp.second.substr(5), model)) { auto it = oc->tex.find(key); if (it != oc->tex.end()) t = it->second; }
        } else if (ovp.second.compare(0, 4, "cop/") == 0) {
            t = GetAppTex(ovp.second);
        }
        if (t) { over[key] = t; ++nCorp; if (const Box* b = FindPiece(key)) visible.push_back(b); }
        else FLog("[CORPTEX] AVISO: /cop %s <- '%s': textura indisponivel (peca fica oculta)", ovp.first.c_str(), ovp.second.c_str());
    }

    // 1b) roupas da FemininaNormal (modelo 9): pasta + variante -> material(is) do DFF, por mapa.txt
    if (model == kNormalModel && byIndex && (look.bootSet || look.pantsSet || look.shirtSet)) {
        auto wear = [&](const char* tipo, int set, int var) {
            if (!set) return;
            const std::vector<std::string>* mm = ClothMats(tipo, set);
            if (!mm) { FLog("[CORPTEX] AVISO: sem mapeamento para %s/%d (mapa.txt)", tipo, set); return; }
            RwTexture* t = GetAppTex(std::string("roupa/") + tipo + "/" + std::to_string(set) + "/" + std::to_string(var) + ".png");
            if (!t) return;
            for (const std::string& m : *mm) { over[m] = t; ++nApp; if (const Box* b = FindPiece(m)) visible.push_back(b); }
        };
        wear("boot", look.bootSet, look.bootVar);
        wear("pants", look.pantsSet, look.pantsVar);
        wear("tshirts", look.shirtSet, look.shirtVar);
    }
    // 1c) roupa intima (corpo a mostra): so quando ha tom de pele; some onde uma roupa cobre
    if (model == kNormalModel && byIndex && look.tone && look.under != 9) {
        RwTexture* ut = GetSolidTex(look.under ? look.under : 1);
        for (const char* nm : {"fantasy_m_underwear"}) {
            const Box* ub = FindPiece(nm);
            bool covered = false;
            for (const Box* p : visible) if (ub && p != ub && PieceCovers(*p, *ub)) { covered = true; break; }
            if (covered) { if (hideTex) { over[nm] = hideTex; ++nHidden; } }
            else if (ut) { over[nm] = ut; ++nApp; }
        }
    }

    // 2) rosto, pele e cabelo MASCULINOS (so no modo indice). CORRECAO: este bloco usa as texturas do masculino (heads/, pele/torso|leg|feet).
    // As skins FEMININAS (9/272) NAO podem passar por aqui: antes ele gravava o rosto/pele masculinos em body.head1/torso/leg/feet em `over`
    // e o ramo feminino (mais abaixo) PULA tudo que ja esta em `over`, entao as texturas 9/heads, 9/torso, 9/leg e 9/feet nunca eram usadas
    // (rosto masculino com couro, corpo masculino e, no tom 5 rosto 6, a variante transparente do masculino = cabeca sem rosto).
    // CORRECAO (cabeca sumia na PREVIA do /provador do 7): a base masculina (RPC 231, compartilhada com o 271) pode estar ativa (tom/rosto
    // salvos antes). Ela poe a textura do rosto so em body.head1 e OCULTA body.head2..5; com os slots suspensos na previa (abaixo) ninguem
    // devolvia a cabeca que a previa mostra (head2..5 do molde) = cabeca invisivel ate APLICAR. Na previa do 7 o molde manda no corpo/rosto
    // (o 271 usa a base na propria previa, entao nao entra nesta regra).
    const bool previewSuspend = s_localPreview.load() && pNetGame && pNetGame->GetPlayerPool() && id == pNetGame->GetPlayerPool()->GetLocalPlayerID();
    const bool skipBaseForMoldPreview = previewSuspend && model != kCorpModel;
    if (byIndex && !IsFemModel(model) && !skipBaseForMoldPreview && (look.tone || look.hairStyle)) {
        if (look.tone) {
            const std::string t = std::to_string(look.tone);
            // FORMATO da cabeca: head1..head5 sao 5 malhas (so uma aparece). A base so guarda tom/rosto (textura), entao o formato vem do slot
            // headN do /skin7 (RPC 232) do jogador 271; sem slot = formato 1. Antes a base sempre forcava o formato 1 (o corpo "mudava" ao trocar a corp).
            int headShape = 1;
            if (model == kCorpModel)
                for (const LookSlots::St& st : look.slots) {
                    if (st.est != 2 || st.id < 1 || st.id > SkinSlots::kCount) continue;
                    const char* nm = SkinSlots::kSlots[st.id - 1].name;
                    if (std::strncmp(nm, "head", 4) == 0 && nm[4] >= '1' && nm[4] <= '5' && !nm[5]) headShape = nm[4] - '0';
                }
            if (RwTexture* f = GetAppTex("rosto/" + t + "/" + std::to_string(look.face) + ".png")) {
                over["body.head" + std::to_string(headShape)] = f; ++nApp;
                if (hideTex) for (int h = 1; h <= 5; ++h) if (h != headShape) { over["body.head" + std::to_string(h)] = hideTex; ++nHidden; }
            }
            RwTexture* tTorso = GetAppTex("pele/torso/" + t + ".png");
            RwTexture* tLeg   = GetAppTex("pele/leg/" + t + ".png");
            RwTexture* tFeet  = GetAppTex("pele/feet/" + t + ".png");
            for (const Box& r : kBodyRegions) {
                const std::string name = r.name;
                RwTexture* tex = name.compare(0, 9, "body.feet") == 0 ? tFeet : name.compare(0, 8, "body.leg") == 0 ? tLeg : tTorso;
                if (!tex) continue;
                bool covered = false;
                for (const Box* p : visible) if (PieceCovers(*p, r)) { covered = true; break; }
                if (covered && hideTex) { over[name] = hideTex; ++nHidden; }
                else { over[name] = tex; ++nApp; }
            }
            if (tTorso) { over["body.hand"] = tTorso; ++nApp; }   // maos usam o mesmo PNG do torso (6 tons), nao sao ocultadas por roupa
        }
        if (look.hairStyle) {
            for (int s = 1; s <= CorpMap::kHairStyles; ++s) {
                const std::string key = "fantasy_m_hair" + std::to_string(s);
                if (s == look.hairStyle) {
                    if (RwTexture* h = GetAppTex("cabelo/" + std::to_string(s) + "/" + std::to_string(look.hairColor) + ".png")) { over[key] = h; ++nApp; }
                } else if (hideTex) { over[key] = hideTex; ++nHidden; }
            }
        }
    } else if (!byIndex && !IsFemModel(model) && !skipBaseForMoldPreview && (look.tone || look.hairStyle)) {
        FLog("[CORPTEX] AVISO: rosto/pele/cabelo exigem o modo indice (contagem de materiais igual ao DFF)");
    }
    // CABELOS 7..14 REMOVIDOS (masculino 7/271): fantasy_m_hair7..14 sempre ocultos (hair1..4 seguem normais); o slot (RPC 232) tambem vira oculto no LookSlots::Plan
    if (!IsFemModel(model) && hideTex)
        for (int s = 5; s <= 14; ++s) over["fantasy_m_hair" + std::to_string(s)] = hideTex;

    // 3) slots do /skin7 (RPC 232): valem POR CIMA da base. Oculto = male01; variante = pack/<pasta>/<n>.png; original = textures/<Nome>.png
    // Prévia do /provador ativa no JOGADOR LOCAL: os slots do servidor NÃO são aplicados por cima (senão a variante já salva
    // ganharia da prévia, que vive no molde). Ao confirmar/cancelar a flag cai e o ped é refeito com o snapshot do servidor.
    int nSlot = 0, nSlotMiss = 0;
    // skins FEMININAS (9/272) nunca usam os slots do /skin7: a tabela de slots e MASCULINA (skin_torso/leg/feet = peles masculinas) e,
    // se um snapshot chegasse, as peles masculinas iam para `over` ANTES do bloco feminino e ganhavam das peles 9/torso|leg|feet.
    if (!look.slots.empty() && !previewSuspend && !IsFemModel(model)) {
        if (!byIndex) {
            FLog("[CORPTEX] AVISO: slots do /skin7 exigem o modo indice (contagem de materiais igual ao DFF): ignorados");
        } else {
            std::vector<LookSlots::Op> ops;
            // modelo 7: o que o servidor nao citou = padrao (oculto), NUNCA o que estiver no molde (que e a roupa do jogador local)
            // CORRECAO (271): o policial tem que ter o MESMO corpo do 7. Antes so o 7 usava o plano com padroes; no 271 os slots de
            // corpo nao citados (outras cabecas/cabelos/sobrancelhas...) ficavam com a textura nativa = BRANCOS. Os materiais de roupa
            // da policia (fantasy_m_cop_*) nao fazem parte dos slots, entao nao sao afetados.
            LookSlots::PlanWithDefaults(look.slots, ops);
            for (const LookSlots::Op& op : ops) {
                RwTexture* t = op.kind == LookSlots::kHide ? hideTex : op.kind == LookSlots::kPack ? GetSlotPackTex(op.rel) : GetSlotOrigTex(op.mat);
                if (model == kCorpModel && op.mat.find("underwear") != std::string::npos) continue;   // 271: sem roupa intima
                if (model == kCorpModel && over.find(op.mat) != over.end()) continue;               // 271: a BASE (tom/rosto/cabelo da tela de personalizacao) vence os slots antigos do /skin7
                if (!t) { if (op.kind != LookSlots::kOrig) ++nSlotMiss; continue; }
                over[op.mat] = t; ++nSlot;
            }
        }
    }
    // CORRECAO (271, bracos/ombros/tronco da pele aparecendo POR CIMA da manga): os slots de pele (skin_torso/skin_leg/skin_feet)
    // so conhecem as roupas do /skin7; as pecas da policia (fantasy_m_cop_*) nao entram na conta, entao body.arm*/shoulder*/torso*
    // ficavam com a textura de pele e vazavam pelas mangas compridas (goe, gnr, gnr_negociador, base...). Igual ao modelo 7:
    // regiao do corpo coberta por uma peca VISIVEL da corp = oculta. Mangas curtas (municipal, inem, mec) mantem o braco de fora.
    if (byIndex && model == kCorpModel && hideTex) {
        int nCov = 0;
        for (const Box& r : kBodyRegions) {
            bool covered = false;
            for (const Box* p : visible) if (PieceCovers(*p, r)) { covered = true; break; }
            if (!covered) continue;
            over[r.name] = hideTex; ++nHidden; ++nCov;
        }
        FLog("[CORPTEX] jogador %d modelo 271: %d regiao(oes) de pele cobertas pela roupa foram ocultadas (%d peca(s) visivel(is))", (int)id, nCov, (int)visible.size());
    }
    // CORRECAO (271): o policial NAO usa roupa intima (aparecia como formas cinza/brancas no quadril e nas costas).
    // Oculta por nome (qualquer material com "underwear"/"intima"/"cueca") e por ultimo, para nada reaplicar por cima.
    if (byIndex && IsCopModel(model) && hideTex) {
        int nUnder = 0;
        for (size_t i = 0; i < mats.size(); ++i) {
            const std::string& k = keys[i];
            if (k.empty() || !mats[i]) continue;
            std::string lk = k; for (char& ch : lk) ch = (char)std::tolower((unsigned char)ch);
            if (lk.find("underwear") != std::string::npos || lk.find("intima") != std::string::npos || lk.find("cueca") != std::string::npos || lk.find("panty") != std::string::npos) {
                over[k] = hideTex; ++nHidden; ++nUnder;
            }
        }
        over["fantasy_m_underwear"] = hideTex;
        FLog("[CORPTEX] jogador %d modelo 271: roupa intima ocultada (%d material(is))", (int)id, nUnder);
    }

    // FEMININO (modelo 9 = FemininaNormal, modelo 272 = policial feminina): base propria. Nomes dos materiais = female.dff / female_police.dff
    // (body.*, fantasy_f_*, fantasy_tatto_*); texturas = banco texdb/skins "9/<pasta>/<n>". O 9 veste bota/calca/camisa por pasta+variante;
    // o 272 veste a corp (pecas fantasy_f_cop_* ja tratadas acima). O mapa pasta -> material abaixo e HIPOTESE (mesma logica do masculino:
    // boot 1-4 botas / 5-7 chinelos; pants 1-4 calcas / resto short) - confira no jogo e me diga o que estiver trocado.
    if (byIndex && IsFemModel(model) && hideTex) {
        // pasta -> material: CONFERIDO no config.lua (clothesManage[9]): boot 1-3 chinelos, 4 boot1, 5 boot2, 6 boot3, 7 boot5;
        // pants 1 calcinha (biquini), 2 pants1, 3 pants2, 4 pants4, 5 pants5, 6 short1; tshirts 1 top (biquini), 2..6 torso1..5
        static const char* kFBoot[7]  = {"fantasy_f_slipper1", "fantasy_f_slipper2", "fantasy_f_slipper3", "fantasy_f_boot1", "fantasy_f_boot2", "fantasy_f_boot3", "fantasy_f_boot5"};
        static const char* kFPants[6] = {"fantasy_f_bikinibotton", "fantasy_f_pants1", "fantasy_f_pants2", "fantasy_f_pants4", "fantasy_f_pants5", "fantasy_f_short1"};
        static const char* kFShirt[6] = {"fantasy_f_bikinitop", "fantasy_f_torso1", "fantasy_f_torso2", "fantasy_f_torso3", "fantasy_f_torso4", "fantasy_f_torso5"};
        const bool cop = model == kFemCorpModel;
        int tone = look.tone ? look.tone : 1;
        int face = look.tone ? (look.face ? look.face : 1) : 1;
        if (face > 50) face -= 50;                                               // feminino nao tem "sem corte"
        int hs = look.hairStyle, hc = look.hairColor;
        if (!look.tone && !look.hairStyle) { hs = 1; hc = 1; }       // sem base nenhuma (teste local): pele 1, rosto 1, cabelo 1/1
        if (hs && hc < 1) hc = 1;
        auto P = [&](const std::string& rel) { return GetSlotPackTex(rel); };
        const std::string tn = std::to_string(tone);
        RwTexture* tTor = P("9/torso/" + tn);
        RwTexture* tLeg = P("9/leg/" + tn);
        RwTexture* tFeet = P("9/feet/" + tn);
        RwTexture* tHead = P("9/heads/" + tn + "/" + std::to_string(face));
        const std::string hairMat = "fantasy_f_hair" + std::to_string(hs);
        RwTexture* tHair = hs ? P("9/hair/" + std::to_string(hs) + "/" + std::to_string(hc)) : nullptr;
        bool pantsWorn = false, shirtWorn = false;
        auto wear = [&](const char* type, int set, int var, const char* const* tab, int n, bool& worn) {
            if (cop || set < 1 || set > n) return;
            const std::string rel = FemRel(type, set, var < 1 ? 1 : var);
            RwTexture* t = rel.empty() ? nullptr : P(rel);
            if (t) { over[tab[set - 1]] = t; ++nApp; worn = true; }
        };
        bool bootWorn = false;
        wear("boot", look.bootSet, look.bootVar, kFBoot, 7, bootWorn);
        wear("pants", look.pantsSet, look.pantsVar, kFPants, 6, pantsWorn);
        wear("tshirts", look.shirtSet, look.shirtVar, kFShirt, 6, shirtWorn);
        // padrao do config.lua (defaultClothes[9]): calcinha (pants/1/1) e sutia (tshirts/1/1) quando nao ha calca/camisa; under 9 = nenhuma
        if (!cop && look.under != 9) {
            const int uv = (look.under >= 1 && look.under <= 6) ? look.under : 1;
            if (!pantsWorn) if (RwTexture* ut = P("9/pants/1/" + std::to_string(uv))) { over["fantasy_f_bikinibotton"] = ut; ++nApp; }
            if (!shirtWorn) if (RwTexture* ut = P("9/tshirts/1/" + std::to_string(uv))) { over["fantasy_f_bikinitop"] = ut; ++nApp; }
        }
        // cobertura (config.lua removeParts): partes do corpo ocultadas por cada peca VISIVEL vestida (corp do 272 inclusive)
        std::unordered_set<std::string> covered;
        bool boot5 = false;
        for (const auto& kv : over) {
            if (kv.second == hideTex) continue;
            if (kv.first == "fantasy_f_boot5") boot5 = true;
            for (const FemCover& fc : kFemCover) {
                if (kv.first != fc.mat) continue;
                const char* q = fc.hide;
                while (*q) { const char* e = std::strchr(q, ','); std::string part = e ? std::string(q, (size_t)(e - q)) : std::string(q); covered.insert(part); if (!e) break; q = e + 1; }
            }
        }
        // REGRA DE HIDE (skin 9 feminina, roupas bugadas do provador): pele aparecendo em manchas/remendos por baixo de Jeans, Moletom,
        // Cargo e Rasgada (calca) e de Camiseta/Moletom (camisa). Quando uma dessas pecas esta VISIVEL, esconde TODAS as partes do corpo
        // da regiao (pernas 1-6 / tronco 1-6 + ombros), nao so as listadas no config.lua. So estas pecas; as demais continuam como estavam.
        if (!cop) {
            bool hideLegs = false, hideTorso = false;
            for (const auto& kv : over) {
                if (kv.second == hideTex) continue;
                const std::string& m = kv.first;
                if (m == "fantasy_f_pants1" || m == "fantasy_f_pants2" || m == "fantasy_f_pants4" || m == "fantasy_f_pants5") hideLegs = true;
                else if (m == "fantasy_f_torso4" || m == "fantasy_f_torso5") hideTorso = true;
            }
            if (hideLegs) for (int n = 1; n <= 6; ++n) { covered.insert("body.legleft" + std::to_string(n)); covered.insert("body.legright" + std::to_string(n)); }
            if (hideTorso) { for (int n = 1; n <= 6; ++n) covered.insert("body.torso" + std::to_string(n)); covered.insert("body.shoulderleft"); covered.insert("body.shoulderright"); }
        }
        // REGRA SO DA 272 (policial feminina): com farda visivel, esconde o corpo exposto por baixo (pele aparecendo nas coxas, cintura,
        // bracos). Calca/short da corp -> pernas; camisa/colete da corp -> tronco, bracos e ombros. Maos, cabeca e pes continuam.
        if (cop) {
            bool cPants = false, cTorso = false;
            for (const auto& kv : over) {
                if (kv.second == hideTex || kv.first.compare(0, 14, "fantasy_f_cop_") != 0) continue;
                const std::string nm = kv.first.substr(14);
                if (nm.compare(0, 5, "pants") == 0 || nm.compare(0, 5, "short") == 0) cPants = true;
                else if (nm.compare(0, 5, "torso") == 0 || nm.compare(0, 4, "vest") == 0) cTorso = true;
            }
            if (!look.corp.empty()) { cPants = true; cTorso = true; }      // corp escolhida: a farda cobre tudo, sem depender do nome das pecas
            FLog("[CORPTEX] 272 regra da farda: corp='%s' pernas=%d tronco=%d", look.corp.c_str(), (int)cPants, (int)cTorso);
            for (size_t i = 0; i < mats.size(); ++i) {
                const std::string& k = keys[i];
                if (k.compare(0, 5, "body.") != 0) continue;
                const bool leg = k.compare(0, 8, "body.leg") == 0;
                const bool top = k.compare(0, 10, "body.torso") == 0 || k.compare(0, 8, "body.arm") == 0 || k.compare(0, 13, "body.shoulder") == 0;
                if ((leg && cPants) || (top && cTorso)) covered.insert(k);
            }
        }
        // UNIFORME FEMININO (272): sem boina/chapeu. Qualquer peca da farda com nome de chapeu/boina/bone fica oculta, qualquer corp.
        if (cop) for (size_t i = 0; i < mats.size(); ++i) {
            const std::string& k = keys[i];
            if (!mats[i] || k.compare(0, 14, "fantasy_f_cop_") != 0) continue;
            const std::string nm = k.substr(14);
            if (nm.find("hat") != std::string::npos || nm.find("beret") != std::string::npos || nm.find("boina") != std::string::npos
                || nm.find("cap") != std::string::npos || nm.find("helmet") != std::string::npos) { over[k] = hideTex; ++nHidden; }
        }
        // CORRECAO (regras de cobertura nao apareciam): o bloco "rosto, pele e cabelo" acima (feito para o masculino) ja gravou a textura
        // de PELE em body.arm*/leg*/torso*... do modelo feminino; o laco final pula tudo que ja esta em `over`, entao `covered` nunca
        // valia. Aqui a cobertura SOBRESCREVE: parte do corpo coberta por roupa visivel = oculta (inclusive as que ja tinham pele).
        for (size_t i = 0; i < mats.size(); ++i) {
            const std::string& k = keys[i];
            if (!mats[i] || k.compare(0, 5, "body.") != 0 || !covered.count(k)) continue;
            auto it = over.find(k);
            if (it != over.end() && it->second == hideTex) continue;
            over[k] = hideTex; ++nHidden;
        }
        // EXCLUSIVIDADE FEMININA: toda textura extra (sobrancelha, maquiagem, brinco, relogio, mascara, mochila, tatuagem) vem da pasta 9/
        // do banco. O config.lua aponta alguns itens para pastas do masculino (tattoo/, mask/, backpack/, clock/, eyebrown/): aqui eles
        // viram 9/<mesma pasta> primeiro. So se o banco instalado for antigo (sem a copia 9/) cai na masculina, para nao sumir o item.
        std::string femSrc;
        auto PBrow = [&](const std::string& rel) -> RwTexture* {
            const std::string fem = rel.compare(0, 2, "9/") == 0 ? rel : "9/" + rel;
            const std::string mas = fem.substr(2);
            const bool okFem = SkinTexDb::Ready() && SkinTexDb::Has(DbKey(fem));
            femSrc += (okFem ? " " : " MASC:") + (okFem ? fem : mas);       // vai para o log: prova de onde veio cada extra
            return P(okFem ? fem : mas);
        };
        RwTexture* tBrow = PBrow("9/eyebrown/1");
        // ---- extras do config.lua (so modelos femininos): sobrancelha, maquiagem, acessorios e tatuagens ----
        auto exItem = [&](int k) -> const FemExtraItem* { const int v = look.ex[k]; return (v >= 1 && v <= kFemEx[k].n) ? &kFemEx[k].it[v - 1] : nullptr; };
        auto splitCsv = [](const char* q) { std::vector<std::string> o; while (*q) { const char* e = std::strchr(q, ','); o.emplace_back(e ? std::string(q, (size_t)(e - q)) : std::string(q)); if (!e) break; q = e + 1; } return o; };
        if (const FemExtraItem* it = exItem(0)) if (RwTexture* t = PBrow(it->rel)) tBrow = t;                              // sobrancelha escolhida (body.eyebrown1)
        if (const FemExtraItem* it = exItem(1)) if (RwTexture* t = PBrow(it->rel)) { over["body.makeup1"] = t; ++nApp; }   // maquiagem sobre o rosto 1 (body.makeup1)
        for (int k = 2; k <= 5; ++k) if (const FemExtraItem* it = exItem(k)) if (RwTexture* t = PBrow(it->rel))           // brinco, relogio, mascara, mochila
            for (const std::string& m : splitCsv(it->mats)) if (!m.empty()) { over[m] = t; ++nApp; }
        if (!cop) for (int k = 6; k < kFemExN; ++k) if (const FemExtraItem* it = exItem(k)) {                          // tatuagens (notApply: roupa que cobre)
            bool blocked = false;
            for (const std::string& n : splitCsv(it->na)) { auto f = over.find(n); if (f != over.end() && f->second != hideTex) blocked = true; }
            if (blocked) continue;
            if (RwTexture* t = PBrow(it->rel)) for (const std::string& m : splitCsv(it->mats)) if (!m.empty()) { over[m] = t; ++nApp; }
        }
        auto starts = [](const std::string& k, const char* q) { return k.compare(0, std::strlen(q), q) == 0; };
        int nF = 0;
        std::vector<size_t> femUnnamed;
        for (size_t i = 0; i < mats.size(); ++i) {
            const std::string& k = keys[i];
            if (!mats[i] || over.count(k)) continue;
            if (k.empty()) { femUnnamed.push_back(i); continue; }      // material sem nome: tambem fica oculto (nunca branco)
            RwTexture* t = nullptr; bool hide = false;
            if (starts(k, "body.") && (covered.count(k) || (k == "body.feets2" && !boot5))) { over[k] = hideTex; ++nF; ++nHidden; continue; }   // coberto por roupa (ou pe alternativo sem bota jump)
            if (starts(k, "body.torso") || starts(k, "body.arm") || starts(k, "body.shoulder") || k == "body.hand") t = tTor;
            else if (starts(k, "body.legleft") || starts(k, "body.legright")) t = tLeg;
            else if (k == "body.feets" || k == "body.feets2") t = tFeet;
            else if (k == "body.head1") t = tHead;
            else if (k == "body.eyebrown1") t = tBrow;
            else if (hs && k == hairMat) t = tHair;
            else if (starts(k, "body.head") || starts(k, "body.eyebrown") || starts(k, "body.makeup") || starts(k, "fantasy_f_")
                     || starts(k, "fantasy_tatto_")) hide = true;      // sem textura/escolha: oculto (nunca branco)
            else hide = true;                                          // QUALQUER outro material sem textura atribuida: oculto (corrige as marcas brancas)
            if (!t && !hide) hide = true;
            if (t) { over[k] = t; ++nF; }
            else { if (starts(k, "body.torso") || starts(k, "body.leg") || k == "body.head1") FLog("[CORPTEX] AVISO: textura de '%s' nao encontrada no banco: oculto", k.c_str()); over[k] = hideTex; ++nF; ++nHidden; }
        }
        FLog("[CORPTEX] FEM texturas: cabeca=9/heads/%s/%d corpo=9/torso|leg|feet/%s extras:%s", tn.c_str(), face, tn.c_str(), femSrc.empty() ? " (nenhum)" : femSrc.c_str());
        FLog("[CORPTEX] jogador %d modelo %d (feminino): tom %d rosto %d cabelo %d/%d bota %d/%d calca %d/%d camisa %d/%d: %d material(is)",
             (int)id, model, tone, face, hs, hc, (int)look.bootSet, (int)look.bootVar, (int)look.pantsSet, (int)look.pantsVar, (int)look.shirtSet, (int)look.shirtVar, nF);
    }

    Entry en{id, e, e->m_pRwClump, look, {}, false, 0};
    if (byIndex && IsFemModel(model) && hideTex)
        for (size_t i = 0; i < mats.size(); ++i) if (mats[i] && keys[i].empty()) en.swaps.push_back({mats[i], hideTex, nullptr});
    for (size_t i = 0; i < mats.size(); ++i) {
        if (keys[i].empty() || !mats[i]) continue;
        auto it = over.find(keys[i]);
        if (it != over.end()) en.swaps.push_back({mats[i], it->second, nullptr});
    }

    FLog("[CORPTEX] jogador %d modelo=%d corp='%s' tom=%d rosto=%d cabelo=%d/%d bota=%d/%d calca=%d/%d camisa=%d/%d intima=%d: %zu material(is) trocado(s) de %zu (modo %s) | corp=%d aparencia=%d ocultos=%d",
         (int)id, model, look.corp.c_str(), (int)look.tone, (int)look.face, (int)look.hairStyle, (int)look.hairColor,
         (int)look.bootSet, (int)look.bootVar, (int)look.pantsSet, (int)look.pantsVar, (int)look.shirtSet, (int)look.shirtVar, (int)look.under, en.swaps.size(), mats.size(),
         byIndex ? "indice" : "nome", nCorp, nApp, nHidden);
    if (!look.slots.empty()) FLog("[CORPTEX] jogador %d: %zu slot(s) do /skin7 -> %d material(is) por slot, %d sem textura", (int)id, look.slots.size(), nSlot, nSlotMiss);
    if (en.swaps.empty()) { SetInfo("nenhum material do ped casou com o visual pedido"); return; }

    if (s_entries.empty()) { s_firstEntryMs = NowMs(); s_totalRenders = 0; s_warnedNoHook = false; }
    s_entries.push_back(std::move(en));
    g_active.store((int)s_entries.size());
    SetInfo("jogador " + std::to_string(id) + ": visual aplicado (" + std::to_string(s_entries.back().swaps.size()) + " material(is))");
}

void Reconcile(PLAYERID id)
{
    const Look& look = s_look[id];
    CEntityGTA* e = GetEnt(id);
    Entry* en = FindEntry(id);

    if (!e || !IsHostModel((int)e->GetModelId()) || !e->m_pRwClump) { if (en) DropEntry(id); s_tried[id].valid = false; return; }   // ped ainda nao existe / outra skin
    Tried& t = s_tried[id];
    if (t.valid && t.ent == (void*)e && t.clump == e->m_pRwClump && t.look == look) return;                                         // em dia (ou ja tentado)
    if (en) DropEntry(id);                                                                                                           // ped/clump recriado ou visual mudou
    t.ent = e; t.clump = e->m_pRwClump; t.look = look; t.valid = true;
    BuildEntry(id, e, look);
}

void ForgetWant(PLAYERID id)
{
    DropEntry(id);
    s_look[id] = Look{}; s_tried[id] = Tried{};
    s_wantIds.erase(std::remove(s_wantIds.begin(), s_wantIds.end(), id), s_wantIds.end());
}

// Jogador REMOTO do modelo 7 sem nenhum visual recebido (acabou de aparecer, o servidor ainda nao mandou, ou ele esta todo no
// padrao): sem isto o ped usava o molde compartilhado = a roupa do jogador local ("todo mundo com a mesma roupa"). Aplica o
// visual padrao do servidor (Look_ApplyDefault) ate o RPC 231/232 chegar; quando chegar, substitui. So thread do jogo.
// Autocura: jogador remoto visivel que continua so com o visual SINTETICO (padrao) = o 231/232 dele nao chegou (ou chegou
// antes do ped existir e foi descartado). Pede ao servidor ("/lookx need <id>") 4 vezes: 2 s, 5 s, 10 s e 20 s depois.
// O servidor responde com o visual REAL (force). Contadores zeram quando chega visual real ou no stream-out.
uint64_t s_synthSince[MAX_PLAYERS] = {};
uint8_t  s_askN[MAX_PLAYERS]       = {};

void ResetAsk(PLAYERID id) { if (id < MAX_PLAYERS) { s_synthSince[id] = 0; s_askN[id] = 0; } }

void AskServerLook(PLAYERID id, uint64_t now)
{
    static const uint64_t kAt[4] = { 2000, 5000, 10000, 20000 };
    if (!s_synthSince[id]) { s_synthSince[id] = now; return; }
    if (s_askN[id] >= 4 || now - s_synthSince[id] < kAt[s_askN[id]]) return;
    ++s_askN[id];
    char buf[40]; std::snprintf(buf, sizeof(buf), "/lookx need %d", (int)id);
    if (pNetGame) pNetGame->SendChatCommand(buf);
    FLog("[CORPTEX] jogador %d ainda sem visual do servidor: pedido %d/4 (%s)", (int)id, (int)s_askN[id], buf);
}

void SynthesizeDefaults()
{
    CPlayerPool* pool = pNetGame ? pNetGame->GetPlayerPool() : nullptr;
    if (!pool) return;
    const PLAYERID me = pool->GetLocalPlayerID();
    static const std::vector<LookSlots::St> kDefault = LookSlots::DefaultSlots();
    for (PLAYERID id = 0; id < MAX_PLAYERS; ++id) {
        if (id != me && !pool->GetSlotState(id)) continue;
        if (id != me) {
            if (s_look[id].synthetic) { if (GetEnt(id)) AskServerLook(id, NowMs()); else s_synthSince[id] = 0; }
            else if (s_look[id].Active()) ResetAsk(id);
        }
        if (s_look[id].synthetic && s_look[id].slots.empty()) {              // padrao do 271 (sem slots): solta se o ped deixou de ser 271
            CEntityGTA* e0 = GetEnt(id);
            if (!e0 || (int)e0->GetModelId() != kCorpModel) ForgetWant(id);
        }
        if (s_look[id].Active()) continue;                                   // ja tem estado (recebido ou sintetizado)
        CEntityGTA* e = GetEnt(id);
        if (!e || !e->m_pRwClump) continue;
        if ((int)e->GetModelId() == kCorpModel) {                            // 271 sem NENHUM visual (nem o local): aparencia padrao, sem corp
            Look l271; l271.tone = 1; l271.face = 1; l271.hairStyle = 1; l271.hairColor = 1; Sanitize(l271); l271.synthetic = true;
            s_look[id] = std::move(l271); s_tried[id].valid = false;
            if (std::find(s_wantIds.begin(), s_wantIds.end(), id) == s_wantIds.end()) s_wantIds.push_back(id);
            continue;
        }
        if (id == me || (int)e->GetModelId() != kNormalModel) continue;
        Look l; l.slots = kDefault; l.synthetic = true;
        s_look[id] = std::move(l); s_tried[id].valid = false;
        if (std::find(s_wantIds.begin(), s_wantIds.end(), id) == s_wantIds.end()) s_wantIds.push_back(id);
    }
}

void Push(Cmd::Kind k, PLAYERID id, const Look& look)
{
    Cmd c{k, id, look};
    std::lock_guard<std::mutex> l(s_qMutex);
    s_q.push_back(std::move(c));
}

void PushLook(PLAYERID id, const Look& l) { Push(l.Active() ? Cmd::Set : Cmd::Clear, id, l); }

// ---- RPC -------------------------------------------------------------------------------------
// formato: uint16 playerid | uint8 len | char corp[len] | uint8 tom | uint8 rosto | uint8 estiloCabelo | uint8 corCabelo |
//          uint8 botaPasta | botaVar | calcaPasta | calcaVar | camisaPasta | camisaVar | intima
void ScrCorpTex(RPCParameters* rpcParams)
{
    RakNet::BitStream bs((unsigned char*)rpcParams->input, (rpcParams->numberOfBitsOfData / 8) + 1, false);
    PLAYERID id = 0; uint8_t len = 0; char corp[16] = {};
    Look l;
    if (!bs.Read(id) || id >= MAX_PLAYERS) return;
    if (!bs.Read(len) || len >= sizeof(corp)) return;
    if (len && !bs.Read(corp, len)) return;
    if (!bs.Read(l.tone) || !bs.Read(l.face) || !bs.Read(l.hairStyle) || !bs.Read(l.hairColor)) return;
    if (!bs.Read(l.bootSet) || !bs.Read(l.bootVar) || !bs.Read(l.pantsSet) || !bs.Read(l.pantsVar) ||
        !bs.Read(l.shirtSet) || !bs.Read(l.shirtVar) || !bs.Read(l.under)) return;
    for (int i = 0; i < kFemExN; ++i) if (!bs.Read(l.ex[i])) break;          // extras femininos (opcionais: servidor antigo nao manda)
    corp[len] = 0; l.corp = corp;
    Sanitize(l);

    CPlayerPool* pool = pNetGame ? pNetGame->GetPlayerPool() : nullptr;
    if (pool && id == pool->GetLocalPlayerID()) { std::lock_guard<std::mutex> g(s_qMutex); s_localLook = l; }   // mantem o espelho dos comandos
    PushLook(id, l);
}

// RPC 232: snapshot dos slots do /skin7 (ver LookSlots.h). O eco do servidor para o proprio dono entra aqui tambem: ele so
// ADICIONA trocas por render no ped; nunca mexe no molde do /skin7 local nem na base (231).
void ScrLookSlots(RPCParameters* rpcParams)
{
    RakNet::BitStream bs((unsigned char*)rpcParams->input, (rpcParams->numberOfBitsOfData / 8) + 1, false);
    uint16_t id = 0; std::vector<LookSlots::St> st; std::string err;
    if (!LookSlots::Parse(bs, id, st, err)) { FLog("[CORPTEX] RPC %d ignorado: %s", RPC_CorpSlots, err.c_str()); return; }
    if (id >= MAX_PLAYERS) { FLog("[CORPTEX] RPC %d: playerid %d invalido", RPC_CorpSlots, (int)id); return; }
    FLog("[CORPTEX] RPC %d recebido: jogador %d, %zu slot(s)", RPC_CorpSlots, (int)id, st.size());
    {
        CPlayerPool* pool = pNetGame ? pNetGame->GetPlayerPool() : nullptr;
        if (pool && id == pool->GetLocalPlayerID())      // eco do servidor para o dono: autoridade do /provador
        {
            std::lock_guard<std::mutex> g(s_srvMutex);
            s_srvSlots.clear();
            for (const LookSlots::St& x : st) s_srvSlots.push_back(LocalSlot{x.id, x.est, x.var});
            s_srvHave = true;
            ++s_srvVer;
        }
    }
    Look l; l.slots = std::move(st);
    Push(Cmd::Slots, (PLAYERID)id, l);
}

} // namespace

void Register(RakClientInterface* rak)   { rak->RegisterAsRemoteProcedureCall(&RPC_CorpTex, ScrCorpTex); rak->RegisterAsRemoteProcedureCall(&RPC_CorpSlots, ScrLookSlots); }
void Unregister(RakClientInterface* rak)
{
    rak->UnregisterAsRemoteProcedureCall(&RPC_CorpTex); rak->UnregisterAsRemoteProcedureCall(&RPC_CorpSlots);
    std::lock_guard<std::mutex> g(s_srvMutex);        // desconectou: o snapshot do servidor deixa de valer
    s_srvSlots.clear(); s_srvHave = false; ++s_srvVer;
}

void SetLocalPreview(bool on) { s_localPreview.store(on); }

bool LocalSlots(std::vector<LocalSlot>& out, uint32_t& ver)
{
    std::lock_guard<std::mutex> g(s_srvMutex);
    out = s_srvSlots;
    ver = s_srvVer;
    return s_srvHave;
}

void ClearAll()
{
    { std::lock_guard<std::mutex> g(s_srvMutex); s_srvSlots.clear(); s_srvHave = false; ++s_srvVer; }   // nova conexao: nada vale da sessao anterior
    { std::lock_guard<std::mutex> l(s_qMutex); s_q.clear(); s_localLook = Look{}; }
    Push(Cmd::Release, 0xFFFF, Look{});       // 0xFFFF = todos (executado no Process, na thread do jogo)
}

void OnPlayerStreamIn(PLAYERID) { /* o Process reaplica sozinho assim que o ped existir com o modelo certo */ }

void OnPlayerStreamOut(PLAYERID id)
{
    if (id < MAX_PLAYERS) Push(Cmd::Release, id, Look{});      // solta ANTES do ped morrer (servidor reenvia no stream-in)
}

void Process()
{
    std::vector<Cmd> cmds;
    { std::lock_guard<std::mutex> l(s_qMutex); cmds.swap(s_q); }

    for (const Cmd& c : cmds) {
        if (c.kind == Cmd::Release && c.id == 0xFFFF) { while (!s_wantIds.empty()) ForgetWant(s_wantIds.back()); continue; }
        if (c.kind == Cmd::Reload) {            // /roupa recarregar: le mapa.txt de novo e refaz todo mundo
            s_clothMapLoaded = false;
            for (PLAYERID id : s_wantIds) s_tried[id].valid = false;
            continue;
        }
        if (c.id >= MAX_PLAYERS) continue;
        if (c.kind == Cmd::Set) {                           // base (231): NAO apaga os slots (232) ja recebidos
            if (std::find(s_wantIds.begin(), s_wantIds.end(), c.id) == s_wantIds.end()) s_wantIds.push_back(c.id);
            Look nl = c.look;
            if (!s_look[c.id].synthetic) nl.slots = s_look[c.id].slots;     // o padrao sintetizado nao conta como slots recebidos
            s_look[c.id] = std::move(nl); s_tried[c.id].valid = false;
        } else if (c.kind == Cmd::Slots) {                  // slots (232): NAO apaga a base (231)
            Look nl = s_look[c.id]; nl.slots = c.look.slots; nl.synthetic = false;
            if (!nl.Active()) { ForgetWant(c.id); continue; }
            if (std::find(s_wantIds.begin(), s_wantIds.end(), c.id) == s_wantIds.end()) s_wantIds.push_back(c.id);
            s_look[c.id] = std::move(nl); s_tried[c.id].valid = false;
        } else if (c.kind == Cmd::Clear && !s_look[c.id].slots.empty() && !s_look[c.id].synthetic) {   // base zerada (231 vazio): mantem so os slots
            Look nl; nl.slots = s_look[c.id].slots;
            s_look[c.id] = std::move(nl); s_tried[c.id].valid = false;
        } else {                                            // Clear sem slots, ou Release (stream-out/nova conexao): solta tudo
            if (c.kind == Cmd::Release) ResetAsk(c.id);
            ForgetWant(c.id);
        }
    }

    {   // a prévia do /provador começou/terminou: refaz o ped local (com ou sem os slots do servidor)
        const bool pv = s_localPreview.load();
        if (pv != s_localPreviewSeen) {
            s_localPreviewSeen = pv;
            if (pNetGame && pNetGame->GetPlayerPool()) {
                const PLAYERID me = pNetGame->GetPlayerPool()->GetLocalPlayerID();
                if (me < MAX_PLAYERS) s_tried[me].valid = false;
            }
        }
    }
    SynthesizeDefaults();
    for (size_t i = 0; i < s_wantIds.size(); ++i) Reconcile(s_wantIds[i]);   // ped novo, modelo trocado, clump recriado...

    const uint64_t now = NowMs();
    for (size_t i = 0; i < s_graveyard.size();) {
        if (now - s_graveyard[i].second >= kGraveyardMs) { RwTextureDestroy(s_graveyard[i].first); s_graveyard.erase(s_graveyard.begin() + (long)i); }
        else ++i;
    }
    EvictCaches();

    if (!s_entries.empty() && !s_warnedNoHook && s_totalRenders == 0 && now - s_firstEntryMs > 5000) {
        s_warnedNoHook = true;
        FLog("[CORPTEX] AVISO: ha %zu ped(s) com visual ativo mas CEntity::Render nunca foi chamado para eles em 5 s. "
             "CPed::Render nao passa por CEntity::Render neste build: e preciso um hook em CPed::Render (offset a localizar no Ghidra).", s_entries.size());
    }
}

bool BeginRender(void* entity)
{
    CEntityGTA* e = static_cast<CEntityGTA*>(entity);
    if (!e || !e->IsPed()) return false;
    for (Entry& en : s_entries) {
        if (en.ent != entity) continue;
        if (e->m_pRwClump != en.clump) return false;        // clump trocado desde o ultimo Process: nao toca em ponteiros velhos
        for (Swap& s : en.swaps) { s.saved = s.mat->texture; s.mat->texture = s.repl; }
        en.swapped = true;
        ++s_totalRenders;
        if (en.renders++ == 0) FLog("[CORPTEX] render do jogador %d interceptado (%zu troca(s))", (int)en.id, en.swaps.size());
        return true;
    }
    return false;
}

void EndRender(void* entity)
{
    for (Entry& en : s_entries) {
        if (en.ent != entity || !en.swapped) continue;
        for (Swap& s : en.swaps) s.mat->texture = s.saved;
        en.swapped = false;
        return;
    }
}

// ---- comandos de chat (so o seu proprio ator) ---------------------------------------------------
namespace {

std::string Trim(std::string a)
{
    while (!a.empty() && a.front() == ' ') a.erase(a.begin());
    while (!a.empty() && a.back() == ' ') a.pop_back();
    return a;
}

std::vector<int> Ints(const std::string& a)
{
    std::vector<int> v; size_t i = 0;
    while (i < a.size()) {
        while (i < a.size() && (a[i] == ' ')) ++i;
        if (i >= a.size()) break;
        size_t j = i; bool neg = false;
        if (a[j] == '-') { neg = true; ++j; }
        size_t k = j; int n = 0;
        while (k < a.size() && a[k] >= '0' && a[k] <= '9' && k - j < 4) { n = n * 10 + (a[k] - '0'); ++k; }
        if (k == j) return {-1000};                          // lixo
        v.push_back(neg ? -n : n); i = k;
        if (i < a.size() && a[i] != ' ') return {-1000};
    }
    return v;
}

std::string Describe(const Look& l)
{
    std::string s = "corp=" + (l.corp.empty() ? std::string("-") : l.corp);
    s += " | tom=" + (l.tone ? std::to_string(l.tone) + " (" + kToneNames[l.tone] + ")" : std::string("-"));
    s += " | rosto=" + (l.face ? std::to_string(l.face) : std::string("-"));
    s += " | cabelo=" + (l.hairStyle ? std::to_string(l.hairStyle) + "/cor " + std::to_string(l.hairColor) : std::string("-"));
    auto pv = [](uint8_t set, uint8_t var) { return set ? std::to_string(set) + "/" + std::to_string(var) : std::string("-"); };
    s += " | bota=" + pv(l.bootSet, l.bootVar) + " calca=" + pv(l.pantsSet, l.pantsVar) + " camisa=" + pv(l.shirtSet, l.shirtVar);
    s += " | intima=" + (l.under == 9 ? std::string("nenhuma") : std::to_string(l.under ? l.under : 1));
    if (!l.ov.empty()) { s += " | cop:"; for (const auto& o : l.ov) s += " " + o.first + "=" + o.second; }
    return s;
}

// aplica uma alteracao no espelho local e enfileira o visual completo
template <class F> std::string ApplyLocal(PLAYERID me, F&& edit)
{
    Look l;
    { std::lock_guard<std::mutex> g(s_qMutex); l = s_localLook; }
    edit(l);
    Sanitize(l);
    { std::lock_guard<std::mutex> g(s_qMutex); s_localLook = l; }
    PushLook(me, l);
    return "[CORPTEX] " + Describe(l);
}

// quantas variantes a pasta tem em disco (1.png, 2.png, ... sem buraco)
int CountVariants(const char* tipo, int set)
{
    int n = 0;
    while (n < 200) {
        std::string pr;
        if (!CorpMap::PackRelFor("roupa/" + std::string(tipo) + "/" + std::to_string(set) + "/" + std::to_string(n + 1) + ".png", pr)
            || !SkinTexDb::Has(DbKey(pr))) break;
        ++n;
    }
    return n;
}

} // namespace

std::string DebugCommand(const std::string& argsIn)     // /corp
{
    const std::string a = SkinImg::Lower(Trim(argsIn));
    CPlayerPool* pool = pNetGame ? pNetGame->GetPlayerPool() : nullptr;
    if (!pool) return "[CORPTEX] conecte-se a um servidor primeiro";
    const PLAYERID me = pool->GetLocalPlayerID();

    if (a.empty() || a == "info") {
        std::string s; { std::lock_guard<std::mutex> l(s_infoMutex); s = s_info; }
        return "[CORPTEX] " + s + " | ativos=" + std::to_string(g_active.load()) + " | uso: /corp <nome> | limpar | lista | 271 | 7  -  /cop lista";
    }
    if (a == "lista" || a == "list") {
        std::string s;
        for (const std::string& c : ListCorps()) s += (s.empty() ? "" : ", ") + c;
        return s.empty() ? "[CORPTEX] nenhuma corp em SAMP/skins/textures/" + std::string(kSkinFolder) + "/ nem em SAMP/skins/pack/corp/" : "[CORPTEX] corps: " + s;
    }
    if (a == "limpar" || a == "clear" || a == "off" || a == "reset") return ApplyLocal(me, [](Look& l) { l.corp.clear(); });
    if (a == "272" || a.compare(0, 4, "272 ") == 0) {   // teste da policial feminina: /corp272 [lista | <corp> | limpar]
        const std::string arg = Trim(a.substr(3));
        const auto corps272 = ListCorps(kFemCorpModel);
        if (arg == "lista" || arg == "list") {
            std::string s;
            for (const std::string& c : corps272) s += (s.empty() ? "" : ", ") + c;
            return s.empty() ? "[CORPTEX] 272: nenhuma corp em 272/corp/ no banco texdb/skins (instale o banco novo)" : "[CORPTEX] 272 corps: " + s;
        }
        CLocalPlayer* lp = pool->GetLocalPlayer();
        if (!lp || !lp->GetPlayerPed()) return "[CORPTEX] ped local indisponivel";
        if (corps272.empty()) return "[CORPTEX] 272: nenhuma corp em 272/corp/ no banco texdb/skins (instale o banco novo)";
        std::string corp = arg;
        if (arg == "limpar" || arg == "clear" || arg == "off" || arg == "reset") corp.clear();
        else if (corp.empty()) corp = std::find(corps272.begin(), corps272.end(), "pf") != corps272.end() ? "pf" : corps272.front();
        else if (std::find(corps272.begin(), corps272.end(), corp) == corps272.end()) return "[CORPTEX] 272: corp '" + corp + "' nao existe (use /corp272 lista)";
        lp->GetPlayerPed()->SetModelIndex(272u);
        const std::string r = ApplyLocal(me, [&](Look& l) { l.corp = corp; });
        return "[CORPTEX] ator no modelo 272 (policial feminina, so teste local) corp '" + (corp.empty() ? std::string("nenhuma") : corp) + "'  -  /corp272 lista | <corp> | limpar  -  " + r;
    }
    if (a == "271" || a == "7") {   // teste: coloca o SEU ator no modelo (271 = policia, 7 = male normal); depois use /corp <nome>
        CLocalPlayer* lp = pool->GetLocalPlayer();
        if (!lp || !lp->GetPlayerPed()) return "[CORPTEX] ped local indisponivel";
        lp->GetPlayerPed()->SetModelIndex((unsigned int)std::atoi(a.c_str()));
        return "[CORPTEX] ator no modelo " + a + (a == "271" ? " (policia: /corp lista, /cop lista)" : " (male normal: /rosto /cabelo /pele /camisa /calca /bota)");
    }

    if (!ValidName(a)) return "[CORPTEX] nome invalido (use so a-z 0-9 _ -, ate 15)";
    const auto corps = ListCorps();
    if (std::find(corps.begin(), corps.end(), a) == corps.end()) return "[CORPTEX] corp '" + a + "' nao existe (use /corp lista)";
    return ApplyLocal(me, [&](Look& l) { l.corp = a; });
}

// ---- API do /provador FEMININO ------------------------------------------------------------------------------------------
bool Base::operator==(const Base& o) const {
    return tone == o.tone && face == o.face && hairStyle == o.hairStyle && hairColor == o.hairColor && bootSet == o.bootSet && bootVar == o.bootVar &&
           pantsSet == o.pantsSet && pantsVar == o.pantsVar && shirtSet == o.shirtSet && shirtVar == o.shirtVar && under == o.under &&
           std::memcmp(ex, o.ex, sizeof(ex)) == 0 && std::strncmp(corp, o.corp, sizeof(corp)) == 0;
}

int LocalModel()
{
    CPlayerPool* pool = pNetGame ? pNetGame->GetPlayerPool() : nullptr;
    if (!pool) return 0;
    CEntityGTA* e = GetEnt(pool->GetLocalPlayerID());
    return e ? (int)e->GetModelId() : 0;
}

static Base ToBase(const Look& l)
{
    Base b; b.tone = l.tone; b.face = l.face; b.hairStyle = l.hairStyle; b.hairColor = l.hairColor; b.bootSet = l.bootSet; b.bootVar = l.bootVar;
    b.pantsSet = l.pantsSet; b.pantsVar = l.pantsVar; b.shirtSet = l.shirtSet; b.shirtVar = l.shirtVar; b.under = l.under;
    std::memcpy(b.ex, l.ex, sizeof(b.ex));
    std::strncpy(b.corp, l.corp.c_str(), sizeof(b.corp) - 1);
    return b;
}

// 271: o servidor so tem a base (231) depois que o jogador salva pela tela nova; antes disso o visual dele vem dos SLOTS do /skin7 (232).
// Para a tela de personalizacao partir do que o jogador JA ve (e a troca de corp nao mudar o corpo), le tom/rosto/cabelo dos slots.
static void DeriveBaseFromSlots(Look& l)
{
    std::vector<LocalSlot> sl; uint32_t ver = 0;
    if (!LocalSlots(sl, ver) || sl.empty()) return;
    int tone = 0, face = 0, hs = 0, hc = 0;
    for (const LocalSlot& x : sl) {
        if (x.id < 1 || x.id > SkinSlots::kCount || x.est != 2) continue;
        const char* nm = SkinSlots::kSlots[x.id - 1].name;
        if (std::strcmp(nm, "skin_torso") == 0) tone = x.var;
        else if (std::strncmp(nm, "head", 4) == 0 && nm[4] >= '1' && nm[4] <= '5' && !nm[5]) { if (x.var >= 100) { face = x.var % 100; if (!tone) tone = x.var / 100; } }
        else if (std::strncmp(nm, "hair", 4) == 0 && nm[4] >= '1' && nm[4] <= CorpMap::kHairStyles + '0' && !nm[5]) { hs = nm[4] - '0'; hc = x.var; }
    }
    if (tone < 1 || tone > CorpMap::kTones) tone = 0;
    if (tone) {   // rosto 51..50+N = sem corte: mantem o modo
        const int off = face > 50 ? 50 : 0;
        l.tone = (uint8_t)tone; l.face = (uint8_t)(std::clamp(face - off, 1, kFaceVariants[tone]) + off);
    }
    if (hs) { l.hairStyle = (uint8_t)hs; l.hairColor = (uint8_t)std::clamp(hc, 1, kHairColors[hs]); }
}

bool GetLocalBase(Base& out)
{
    Look l; { std::lock_guard<std::mutex> g(s_qMutex); l = s_localLook; }
    if (!l.tone && !l.hairStyle && LocalModel() == kCorpModel) DeriveBaseFromSlots(l);
    if (!l.tone && !l.hairStyle && !l.bootSet && !l.pantsSet && !l.shirtSet && !l.under && l.corp.empty()) { l.tone = 1; l.face = 1; l.hairStyle = 1; l.hairColor = 1; }
    out = ToBase(l);
    return true;
}

void PreviewLocalBase(const Base& b)
{
    CPlayerPool* pool = pNetGame ? pNetGame->GetPlayerPool() : nullptr;
    if (!pool) return;
    const PLAYERID me = pool->GetLocalPlayerID();
    ApplyLocal(me, [&](Look& l) {
        l.tone = b.tone; l.face = b.face; l.hairStyle = b.hairStyle; l.hairColor = b.hairColor; l.bootSet = b.bootSet; l.bootVar = b.bootVar;
        l.pantsSet = b.pantsSet; l.pantsVar = b.pantsVar; l.shirtSet = b.shirtSet; l.shirtVar = b.shirtVar; l.under = b.under; l.corp = b.corp; std::memcpy(l.ex, b.ex, sizeof(l.ex));
    });
}

bool SendLocalBase(const Base& b)
{
    if (!pNetGame) return false;
    char buf[240];
    int n = std::snprintf(buf, sizeof(buf), "/lookx base %d %d %d %d %d %d %d %d %d %d %d %s", (int)b.tone, (int)b.face, (int)b.hairStyle, (int)b.hairColor,
                  (int)b.bootSet, (int)b.bootVar, (int)b.pantsSet, (int)b.pantsVar, (int)b.shirtSet, (int)b.shirtVar, (int)b.under, b.corp[0] ? b.corp : "-");
    for (int i = 0; i < kFemExN && n > 0 && n < (int)sizeof(buf) - 6; ++i) n += std::snprintf(buf + n, sizeof(buf) - (size_t)n, " %d", (int)b.ex[i]);   // extras: 12 numeros apos a corp
    pNetGame->SendChatCommand(buf);
    return true;
}

int FemExtraCount(int k) { return (k >= 0 && k < kFemExN) ? kFemEx[k].n : 0; }
const char* FemExtraName(int k, int i) { return (k >= 0 && k < kFemExN && i >= 1 && i <= kFemEx[k].n) ? kFemEx[k].it[i - 1].name : ""; }

// variantes por pasta do banco texdb/skins (9/boot, 9/pants, 9/tshirts) e rostos/cores (9/heads, 9/hair): contagens conferidas no pack
int FemCount(int kind, int a)
{
    switch (kind) {
        case 0: return (a >= 1 && a <= 6) ? kFaceVariantsF[a] : 0;
        case 1: return (a >= 1 && a <= 5) ? kHairColorsF[a] : 0;
        case 2: return FemBaseN("boot", a) + FemBrandN("boot", a);          // + variantes de marca (louisvuitton/versace)
        case 3: return FemBaseN("pants", a) + FemBrandN("pants", a);
        case 4: return FemBaseN("tshirts", a) + FemBrandN("tshirts", a);
    }
    return 0;
}

int MaleCount(int kind, int a)
{
    switch (kind) {
        case 0: return (a >= 1 && a <= CorpMap::kTones) ? kFaceVariants[a] : 0;
        case 1: return (a >= 1 && a <= CorpMap::kHairStyles) ? kHairColors[a] : 0;
    }
    return 0;
}

std::vector<std::string> FemCorps() { return ListCorps(kFemCorpModel); }
std::vector<std::string> MaleCorps() { return ListCorps(kCorpModel); }

bool SendLocalCorp(const std::string& name)
{
    if (!pNetGame) return false;
    std::string n;
    for (char ch : name) { if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_') n += ch; }   // nome de pasta do banco: nada de espaco/aspas no comando
    pNetGame->SendChatCommand(n.empty() ? "/corp limpar" : ("/corp " + n).c_str());
    return true;
}

std::string VisualCommand(const std::string& cmdIn, const std::string& argsIn)   // /rosto /cabelo /pele /visual
{
    const std::string cmd = SkinImg::Lower(cmdIn), args = Trim(SkinImg::Lower(argsIn));
    CPlayerPool* pool = pNetGame ? pNetGame->GetPlayerPool() : nullptr;
    if (!pool) return "[CORPTEX] conecte-se a um servidor primeiro";
    const PLAYERID me = pool->GetLocalPlayerID();

    if (cmd == "visual") {
        if (args == "limpar" || args == "clear" || args == "reset") return ApplyLocal(me, [](Look& l) { l = Look{}; });
        Look l; { std::lock_guard<std::mutex> g(s_qMutex); l = s_localLook; }
        return "[CORPTEX] " + Describe(l) + " | /rosto <tom> <var> | /pele <tom> | /cabelo <estilo> <cor> | /bota /calca /camisa <pasta> <var> | /intima <0-6> | /roupa lista | /corp <nome> | /cop lista | /visual limpar";
    }

    if (cmd == "roupa") {
        if (args == "limpar" || args == "clear" || args == "reset")
            return ApplyLocal(me, [](Look& l) { l.bootSet = l.bootVar = l.pantsSet = l.pantsVar = l.shirtSet = l.shirtVar = 0; });
        if (args == "recarregar" || args == "reload") {
            Push(Cmd::Reload, me, Look{});
            return "[CORPTEX] mapa de roupas recarregado (textures/9/roupa/mapa.txt)";
        }
        if (args == "lista" || args == "list") {
            std::string s;
            for (const char* t : {"boot", "pants", "tshirts"}) {
                s += std::string(s.empty() ? "" : " | ") + (std::strcmp(t, "boot") == 0 ? "bota" : std::strcmp(t, "pants") == 0 ? "calca" : "camisa") + ":";
                for (int p = 1; p <= kMaxClothSet; ++p) { const int n = CountVariants(t, p); if (n) s += " " + std::to_string(p) + "(" + std::to_string(n) + ")"; }
            }
            return "[CORPTEX] pasta(variantes) - " + s;
        }
        return "[CORPTEX] uso: /roupa limpar | lista | recarregar  -  /bota /calca /camisa <pasta> <variante>  -  /intima <0-6>";
    }

    if (cmd == "cop") {
        // /cop lista | /cop limpar | /cop <peca> off | /cop <peca> <corp> | /cop <peca> base [n]     (so no seu ator, modelo 271)
        std::vector<std::string> w;
        { std::string cur; for (char ch : args + " ") { if (ch == ' ') { if (!cur.empty()) w.push_back(cur); cur.clear(); } else cur.push_back(ch); } }
        static const char* kAll = "belt1 boot1 boot2 hat1 hat2 hat3 pants1 short1 torso1 torso2 torso3 torso4 vest1 vest2 vest3";
        if (w.empty() || w[0] == "lista" || w[0] == "list") {
            Look l; { std::lock_guard<std::mutex> g(s_qMutex); l = s_localLook; }
            std::string st;
            for (const auto& o : l.ov) st += " " + o.first + "=" + o.second;
            return std::string("[CORPTEX] /cop <peca> <corp> | <peca> base [n] | <peca> off | limpar | lista  -  pecas: ") + kAll +
                   " | trocas:" + (st.empty() ? std::string(" nenhuma") : st) + " | corps: /corp lista";
        }
        if (w[0] == "limpar" || w[0] == "clear" || w[0] == "reset") return ApplyLocal(me, [](Look& l) { l.ov.clear(); });
        const std::string piece = w[0];
        if (!CorpMap::CopPieceValid(piece)) return "[CORPTEX] peca invalida '" + piece + "' (pecas: " + kAll + ")";
        if (w.size() < 2) return "[CORPTEX] uso: /cop " + piece + " <corp> | base [n] | off";
        std::string src;
        if (w[1] == "off") src = "off";
        else if (w[1] == "base") {
            int n = 1;
            if (w.size() >= 3) { n = std::atoi(w[2].c_str()); if (n < 1 || n > 99) return "[CORPTEX] variante invalida"; }
            std::string tipo; int pasta = 0;
            if (!CorpMap::CopBaseFolder(piece, tipo, pasta)) return "[CORPTEX] peca sem pasta base";
            const std::string rel = "cop/" + tipo + "/" + std::to_string(pasta) + "/" + std::to_string(n) + ".png";
            std::string pr;
            if (!CorpMap::PackRelFor(rel, pr) || !SkinTexDb::Has(DbKey(pr))) return "[CORPTEX] nao achei no banco texdb/skins: " + pr;
            src = rel;
        } else {
            if (!ValidName(w[1])) return "[CORPTEX] nome de corp invalido";
            if (!CorpExists(w[1])) return "[CORPTEX] corp '" + w[1] + "' nao existe no banco texdb/skins (use /corp lista)";
            if (!SkinTexDb::Has("corp/" + w[1] + "/" + kPiecePrefix + piece)) return "[CORPTEX] a corp '" + w[1] + "' nao tem a peca " + piece + " (corp/" + w[1] + "/" + kPiecePrefix + piece + ")";
            src = "corp:" + w[1];
        }
        return ApplyLocal(me, [&](Look& l) {
            for (auto& o : l.ov) if (o.first == piece) { o.second = src; return; }
            l.ov.emplace_back(piece, src);
            std::sort(l.ov.begin(), l.ov.end());
        });
    }

    const std::vector<int> v = Ints(args);
    if (v.size() == 1 && v[0] == -1000) return "[CORPTEX] use so numeros";

    if (cmd == "bota" || cmd == "calca" || cmd == "camisa") {
        const char* tipo = cmd == "bota" ? "boot" : cmd == "calca" ? "pants" : "tshirts";
        if (v.empty() || v.size() > 2) return "[CORPTEX] uso: /" + cmd + " <pasta> <variante> (0 remove; /roupa lista mostra as pastas)";
        if (v[0] < 0 || v[0] > kMaxClothSet) return "[CORPTEX] pasta invalida";
        auto field = [&](Look& l) -> std::pair<uint8_t*, uint8_t*> {
            return cmd == "bota" ? std::make_pair(&l.bootSet, &l.bootVar) : cmd == "calca" ? std::make_pair(&l.pantsSet, &l.pantsVar) : std::make_pair(&l.shirtSet, &l.shirtVar);
        };
        if (v[0] == 0) return ApplyLocal(me, [&](Look& l) { auto f = field(l); *f.first = 0; *f.second = 0; });
        const int n = CountVariants(tipo, v[0]);
        if (n == 0) return "[CORPTEX] a pasta " + std::to_string(v[0]) + " nao existe em textures/9/roupa/" + tipo;
        if (v.size() == 2 && (v[1] < 1 || v[1] > n)) return "[CORPTEX] a pasta " + std::to_string(v[0]) + " tem variantes de 1 a " + std::to_string(n);
        const int varWanted = v.size() == 2 ? v[1] : 1;
        std::string warn;
        {   // diagnostico no chat: o arquivo existe mas o jogo consegue abrir?
            std::string pf;
            if (!CorpMap::PackRelFor("roupa/" + std::string(tipo) + "/" + std::to_string(v[0]) + "/" + std::to_string(varWanted) + ".png", pf)
                || !SkinTexDb::Has(DbKey(pf))) warn = " | ERRO: textura nao existe no banco texdb/skins: " + pf;
        }
        std::string r = ApplyLocal(me, [&](Look& l) { auto f = field(l); *f.first = (uint8_t)v[0]; if (v.size() == 2) *f.second = (uint8_t)v[1]; else if (!*f.second) *f.second = 1; });
        return r + warn;
    }
    if (cmd == "intima") {
        if (v.size() != 1 || v[0] < 0 || v[0] > 6) return "[CORPTEX] uso: /intima <cor 1-6> (0 = nenhuma): 1 preto, 2 branco, 3 vermelho, 4 azul, 5 rosa, 6 cinza";
        return ApplyLocal(me, [&](Look& l) { l.under = v[0] == 0 ? 9 : (uint8_t)v[0]; });
    }

    if (cmd == "rosto" || cmd == "pele") {
        if (v.empty() || v.size() > (cmd == "rosto" ? 2u : 1u)) return cmd == "rosto" ? "[CORPTEX] uso: /rosto <tom 1-6> <variante> (0 remove)" : "[CORPTEX] uso: /pele <tom 1-6> (0 remove)";
        if (v[0] < 0 || v[0] > 6) return "[CORPTEX] tom de 1 a 6 (pack/heads/1..6)";
        if (v[0] == 0) return ApplyLocal(me, [](Look& l) { l.tone = 0; l.face = 0; });
        if (v.size() == 2 && (v[1] < 1 || v[1] > kFaceVariants[v[0]]))
            return "[CORPTEX] tom " + std::to_string(v[0]) + " tem variantes de 1 a " + std::to_string(kFaceVariants[v[0]]);
        return ApplyLocal(me, [&](Look& l) { l.tone = (uint8_t)v[0]; if (v.size() == 2) l.face = (uint8_t)v[1]; });
    }
    if (cmd == "cabelo") {
        if (v.empty() || v.size() > 2) return "[CORPTEX] uso: /cabelo <estilo 1-4> <cor> (0 remove)";
        if (v[0] < 0 || v[0] > CorpMap::kHairStyles) return "[CORPTEX] estilo de 1 a 4";
        if (v[0] == 0) return ApplyLocal(me, [](Look& l) { l.hairStyle = 0; l.hairColor = 0; });
        if (v.size() == 2 && (v[1] < 1 || v[1] > kHairColors[v[0]]))
            return "[CORPTEX] estilo " + std::to_string(v[0]) + " tem cores de 1 a " + std::to_string(kHairColors[v[0]]);
        return ApplyLocal(me, [&](Look& l) { l.hairStyle = (uint8_t)v[0]; if (v.size() == 2) l.hairColor = (uint8_t)v[1]; });
    }
    return "[CORPTEX] comando desconhecido";
}

} // namespace CorpTex
