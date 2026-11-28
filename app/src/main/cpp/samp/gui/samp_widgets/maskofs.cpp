#include "../../main.h"
#include "../gui.h"
#include "../../net/netgame.h"
#include "maskofs.h"
#include "maskofs_logic.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

extern CNetGame* pNetGame;

namespace
{
	std::mutex                g_mx;
	MaskOfs::State             g_st;
	MaskOfs::Hold              g_hold;
	std::vector<std::string>  g_out;                 // comandos de chat a enviar (descarregados no draw)
	std::atomic<bool>         g_open{ false };
	std::atomic<int>          g_finger{ -1 };

	inline long NowMs()
	{
		using namespace std::chrono;
		return (long)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
	}
	inline void Queue(const std::string& c) { if (!c.empty() && g_out.size() < 64) g_out.push_back(c); }

	// executa a acao de um toque (g_mx ja travado)
	void Perform(const MaskOfs::Hit& h, long now)
	{
		switch (h.act)
		{
		case MaskOfs::Act::Mask:     Queue(MaskOfs::SelectMask(g_st, h.arg)); break;
		case MaskOfs::Act::Gender:   MaskOfs::SelectGen(g_st, h.arg); break;
		case MaskOfs::Act::Dec:      Queue(MaskOfs::Nudge(g_st, h.arg, -1)); g_hold.begin(h.act, h.arg, now); break;
		case MaskOfs::Act::Inc:      Queue(MaskOfs::Nudge(g_st, h.arg, +1)); g_hold.begin(h.act, h.arg, now); break;
		case MaskOfs::Act::PosStep:  g_st.posStep = (g_st.posStep + 1) % 3; break;
		case MaskOfs::Act::RotStep:  g_st.rotStep = (g_st.rotStep + 1) % 3; break;
		case MaskOfs::Act::Save:     Queue(MaskOfs::kSaveCmd); break;
		case MaskOfs::Act::Close:    g_open.store(false); g_finger.store(-1); g_hold.end(); break;
		default: break;
		}
	}

	void DrawBtn(ImGuiRenderer* r, const MaskOfs::R& b, const std::string& label, float fs, bool on, bool danger = false)
	{
		const ImColor bg = on ? ImColor(0, 122, 255, 230) : danger ? ImColor(190, 50, 40, 220) : ImColor(70, 70, 76, 220);
		r->drawRoundedRect(ImVec2(b.x, b.y), ImVec2(b.x + b.w, b.y + b.h), bg, 6.0f * fs / 15.0f, true);
		const ImVec2 ts = r->calculateTextSize(label, fs);
		r->drawText(ImVec2(b.x + (b.w - ts.x) * 0.5f, b.y + (b.h - ts.y) * 0.5f), ImColor(255, 255, 255, 255), label, false, fs);
	}
}

MaskOfsPanel::MaskOfsPanel() : Widget() {}

bool MaskOfsPanel::IsOpen() { return g_open.load(); }
void MaskOfsPanel::Open()
{
	{ std::lock_guard<std::mutex> l(g_mx); g_out.clear(); Queue(MaskOfs::kSyncCmd); g_hold.end(); }
	g_finger.store(-1); g_open.store(true);
}
void MaskOfsPanel::Close() { g_open.store(false); g_finger.store(-1); std::lock_guard<std::mutex> l(g_mx); g_hold.end(); }
void MaskOfsPanel::Toggle() { if (g_open.load()) Close(); else Open(); }

bool MaskOfsPanel::OnServerLine(const std::string& msg)
{
	if (!MaskOfs::IsLine(msg)) return false;
	std::lock_guard<std::mutex> l(g_mx);
	MaskOfs::ParseLine(msg, g_st);
	return true;
}

bool MaskOfsPanel::HandleRawTouch(int type, int num, int x, int y)
{
	if (!g_open.load()) return false;
	if (type == 2)                                                   // push
	{
		if (g_finger.load() >= 0) return false;
		const ImVec2 sc = ImGui::GetIO().DisplaySize;
		const MaskOfs::PanelLayout L = MaskOfs::Compute(sc.x, sc.y);
		const MaskOfs::Hit h = MaskOfs::HitTest(L, (float)x, (float)y);
		if (h.act == MaskOfs::Act::None) return false;                // fora do painel: joystick/camera seguem para o jogo
		g_finger.store(num);
		std::lock_guard<std::mutex> l(g_mx);
		Perform(h, NowMs());
		return true;
	}
	if (g_finger.load() != num) return false;                        // move/pop: so do dedo dono
	if (type == 1) { g_finger.store(-1); std::lock_guard<std::mutex> l(g_mx); g_hold.end(); }
	return true;
}

void MaskOfsPanel::draw(ImGuiRenderer* r)
{
	if (!g_open.load()) return;
	const ImVec2 sc = ImGui::GetIO().DisplaySize;
	const MaskOfs::PanelLayout L = MaskOfs::Compute(sc.x, sc.y);
	if (!(L.panel.w > 0)) return;

	std::vector<std::string> send; MaskOfs::State st; MaskOfs::Hold hold;
	{
		std::lock_guard<std::mutex> l(g_mx);
		if (g_hold.due(NowMs())) Queue(MaskOfs::Nudge(g_st, g_hold.arg, g_hold.act == MaskOfs::Act::Dec ? -1 : +1));   // segurar + / -: repete
		send.swap(g_out); st = g_st; hold = g_hold;
	}
	if (pNetGame) for (const std::string& c : send) pNetGame->SendChatCommand(c.c_str());

	const float s = L.s, fs = 15.0f * s, fsS = 13.0f * s;
	r->drawRoundedRect(ImVec2(L.panel.x, L.panel.y), ImVec2(L.panel.x + L.panel.w, L.panel.y + L.panel.h), ImColor(0, 0, 0, 190), 12.0f * s, true);
	r->drawRoundedRect(ImVec2(L.panel.x, L.panel.y), ImVec2(L.panel.x + L.panel.w, L.panel.y + L.panel.h), ImColor(255, 255, 255, 90), 12.0f * s, false, 1.5f);
	char tt[64]; std::snprintf(tt, sizeof(tt), "Mascara: %s  (/mascaraajuste)", MaskOfs::MaskFull(st.mask));
	r->drawText(ImVec2(L.title.x, L.title.y + 2 * s), ImColor(255, 255, 255, 255), tt, false, fs);
	for (int i = 0; i < MaskOfs::kMasks; ++i) DrawBtn(r, L.mask[i], MaskOfs::MaskName(i), fsS * 0.92f, i == st.mask);
	for (int g = 0; g < MaskOfs::kGen; ++g) DrawBtn(r, L.gen[g], MaskOfs::GenName(g), fsS * 0.92f, g == st.gen);

	const int sm = std::clamp(st.mask, 0, MaskOfs::kMasks - 1), sg = std::clamp(st.gen, 0, MaskOfs::kGen - 1);
	for (int a = 0; a < MaskOfs::kAxes; ++a)
	{
		const MaskOfs::R& row = L.row[a];
		r->drawText(ImVec2(row.x + 2 * s, row.y + (row.h - fsS) * 0.5f - 1 * s), ImColor(230, 230, 230, 255), MaskOfs::AxisName(a), false, fsS);
		const bool hd = hold.on && hold.arg == a;
		DrawBtn(r, L.dec[a], "-", fs * 1.2f, hd && hold.act == MaskOfs::Act::Dec);
		DrawBtn(r, L.inc[a], "+", fs * 1.2f, hd && hold.act == MaskOfs::Act::Inc);
		const std::string v = MaskOfs::Fmt(a, st.v[sm][sg][a]);
		const ImVec2 ts = r->calculateTextSize(v, fs);
		const float vx = L.dec[a].x + L.dec[a].w, vw = L.inc[a].x - vx;
		r->drawText(ImVec2(vx + (vw - ts.x) * 0.5f, row.y + (row.h - ts.y) * 0.5f), ImColor(255, 214, 10, 255), v, false, fs);
	}
	char b[48];
	std::snprintf(b, sizeof(b), "Passo pos: %g m", (double)MaskOfs::kPosSteps[std::clamp(st.posStep, 0, 2)]); DrawBtn(r, L.posStep, b, fsS, false);
	std::snprintf(b, sizeof(b), "Passo giro: %g", (double)MaskOfs::kRotSteps[std::clamp(st.rotStep, 0, 2)]); DrawBtn(r, L.rotStep, b, fsS, false);
	DrawBtn(r, L.save, "Salvar", fs, false);
	DrawBtn(r, L.close, "Fechar", fs, false, true);
}
