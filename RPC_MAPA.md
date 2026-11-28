# MAPA DE RPCs — Máximo RP (consultar ANTES de criar RPC/op novo)
Atualizado em 28/11/2026. Regra: nunca reutilizar um (RPC, op) abaixo. Op novo = próximo livre da lista. Atualize este arquivo no mesmo commit.

## 1) IDs de RPC customizados (id → dono)
| RPC | Dir. | Dono (servidor) | Cliente |
|---|---|---|---|
| 200 | S→C | roupas CJ real | RPC_ScrSetPlayerClothes |
| 201 | S→C | HUD (sem emissor achado no servidor atual) | RPC_ScrSetHud |
| 202 | S→C | maximo_idcard.inc (cartão 3D) | RPC_ScrSetIdCard |
| 203 | S→C | maximo_inv.inc (ops 1-7,9,10,11) **+ maximo_cutscene.inc op 8 (/controles)** — compartilhado de propósito | RPC_ScrInventory |
| 204 | S→C | maximo_mapa.inc | RPC_ScrMap |
| 205 | S→C | maximo_giro.inc | RPC_ScrGiroflex |
| 206 | S→C | maximo_wskin.inc | RPC_ScrWeapSkin |
| 207 | S→C | maximo_flag.inc | RPC_ScrFlag |
| 230 | S→C | customanim.inc | RPC_CustomAnim |
| 231 / 232 | S→C | maximo_look.inc (231 base, 232 slots do /skin7) | RPC_CorpTex / RPC_CorpSlots |
| 233 | S→C | maximo_carregar.inc (/carregar) | RPC_Carry |
| 234 | S→C | maximo_carregar.inc (TGT) | — |
| 240 / 241 | C→S / S→C | maximo_celular.inc | RPC_PhoneRequest / RPC_PhoneEvent |
| 245 | S→C | VÁRIOS (emprego, garagem, patinete, org, perfil, missões, socorro, lojas, empresas, corrida, criar) — ver tabela de ops | RPC_JobsEvent |
| 246 | C→S | VÁRIOS filterscripts via IRPC:246 (ver tabela de ops) | RPC_JobsRequest |
| 247 | S→C | maximo_notify.inc, veiculo.pwn, gamemode | RPC_VehHud |
| 250 | S→C | maximo_conta.inc (token) | — |
| 251 / 252 | S→C / C→S | maximo_avatar.inc | RPC_AvatarIn / RPC_AvatarOut |
| 253 / 254 | S→C / C→S | maximo_central.inc | RPC_CentralIn / RPC_CentralOut |
| livres | | 208-229, 235-239, 242-244, 248-249, 255+ | |
Ganchos do SA-MP (não são nossos): IRPC:26 (EnterVehicle, antiflood), ORPC:164 (WorldVehicleAdd, org.pwn e patinete.pwn trocam o modelo de saída: cada um mexe num modelo diferente).

## 2) RPC 245 (servidor→cliente), op → dono   (cliente: jobs.cpp, JobsUI::OnServerPacket)
0 marcadores 3D (emprego/garagem/patinete/missões: mesmo formato, listas A-D) · 2 resultado (emprego/patinete) · 3 fecha · 4 marcadores emprego · 5 aviso texto livre (emprego/org) · 6 marcadores patinete · 7/9 marcadores (org/garagem) ·
8 chat liberado (org) · 12 /provador liberado (org) · 13 garagem abre · 14 garagem fecha · 15 interação do carro · 16 nota fiscal · 17 fecha nota · 18 loja carrinho · 19 fecha loja · 20 aviso "Informação" (empresas) ·
21 menu jogador · 22 ranking · 23 regras · 24 fecha perfil · 25 estilo de andar (corrida) · **26 ÁREA DA LOJA (carrinho + regras da loja) — lojas.inc** · 27 GPS /marcar · 28 sede · 29 sedes do mapa (org) · 30 baús da moto (garagem) ·
**31 tabela skin→estilo (corrida; ERA 26, colidia com a loja)** · 40-44 missões · 50-52 socorro/ferido · 56 /orglista · 58 tag da org · 70 criar personagem
**Livres: 32-39, 45-49, 53-55, 57, 59-69, 71+.**

## 3) RPC 246 (cliente→servidor), op → dono   (servidor: IRPC:246 em cada filterscript; todos devolvem 1 + ResetReadPointer para repassar)
1 tap NPC por actor (emprego → se não for dele passa p/ org) · 2-7 emprego · 8/9 patinete · 10 tap botão (org) · 11-13 garagem · 14-16 nota fiscal · 17-19 loja · 20-23 menu jogador · 30-33 garagem ·
40-45 missões (emprego.pwn consome esta faixa ANTES do org) · 56/57 /orglista · 70 criar personagem · **80-85 /grupo (org.pwn GRP_OP_*; no cliente OrgPanel envia op+40)**
**Livres: 24-29, 34-39, 46-55, 58-69, 71-79, 86+.**
Atenção: emprego.pwn captura 14-23 e 40-45 por faixa; qualquer op novo nessas faixas nunca chega aos outros filterscripts.

## 4) RPC 247 (servidor→cliente)
1 toast · 2 veículo (combustível/flags/km) · 3 botão "Entrar no porta-malas" · 4 dentro do porta-malas (0/1/2) · **5 marcador do porta-malas/baú (x,y,z,inRing)** · 6 id da conta (gamemode) · **7 jogadores escondidos no porta-malas (ERA 5, colidia)**. Livres: 8+.

## 5) RPC 203 (inventário) ops: 1 FULL · 2 OPEN · 3 GROUND · 4 TRADE · 5 TOAST · 6 HOTBAR · 7 TRAVA DO TIRO · 8 (cutscene: /controles) · 9 THEME (cores/nomes dos ícones) · 10 DURA · 11 PORTA-MALAS. Livres: 12+.
Comandos ocultos C→S (/invx): ... · view 0|1 (aba Inventário/Roupas; o servidor responde com op 1 FULL da aba — cofre de roupas em roupas_<nome>.ini, slots 40).

## 6) Slots de SetPlayerAttachedObject: 4 máscara · 5 patinete · 6 celular (poses) · 7-9 armas no corpo (inventário). Livres: 0-3.
## 7) Ids de modelo: skins locais 11754-11779 · máscaras 11780-11785 · favela 12010+ · livres em model_ids_livres.txt.
## 8) Itens de inventário: 1-8 cartões · 100-999 criados por /criaritem · 1000+arma · 1100-1107 munição · 1110-1115 máscaras · 1200-4999 armas exclusivas · 5001-9999 chaves · 10000+ celular · 40000+ chip · 65001+ placa.

## Como detectar duplicata
Cliente: `grep -n "if (op == N)" jobs.cpp` (um op repetido = o primeiro engole o segundo, silenciosamente). Servidor: procure o número em IRPC:246 de TODOS os filterscripts e nos `PR_UINT8, N` que enviam 245/247.

## Bugs de colisão já achados (28/11/2026)
- 245 op 26: loja × tabela de corrida → carrinho/regras da loja sumiram. Corrida foi para o 31.
- 247 op 5: marcador do porta-malas × lista de escondidos (criada por engano) → escondidos foi para o 7.
- 246 ops 40-45: /grupo × missões → /grupo foi para 80-85.
