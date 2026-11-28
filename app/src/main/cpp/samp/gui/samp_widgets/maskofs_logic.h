#pragma once
// Painel de ajuste das MASCARAS na cabeca (/mascaraajuste sem parametros, so cliente). Mesmo estilo do /celofs.
// Cada toque em + / - vira UM comando de chat: "/mascaraajuste set <mascara 1-6> <sexo 0|1> <eixo 0-6> <valor>" (o servidor aplica ao vivo
// em quem usa a mascara); "Salvar" = "/mascaraajuste salvar" (grava em MaximoRP/mascaras.ini no SERVIDOR). O servidor e' a fonte dos
// valores: o painel pede "/mascaraajuste sync" ao abrir e le as linhas "[MASCOFS] m g x y z rx ry rz esc". Precisa ser admin do jogo.
#include <string>
#include <vector>
#include <cstdio>
#include <cmath>
#include <algorithm>

namespace MaskOfs
{
	constexpr int kMasks = 6, kGen = 2, kAxes = 7;               // x y z rx ry rz escala
	inline const char* MaskName(int i) { static const char* n[kMasks] = { "Saco", "Vader", "Diabo", "Dog", "Gas", "Anon" }; return n[std::clamp(i, 0, kMasks - 1)]; }
	inline const char* MaskFull(int i) { static const char* n[kMasks] = { "Saco", "Darth Vader", "Diabo", "Cachorro", "Gas", "Anonymous" }; return n[std::clamp(i, 0, kMasks - 1)]; }
	inline const char* GenName(int g)  { return g ? "Feminino (skin 9)" : "Masculino (skin 7)"; }
	inline const char* AxisName(int a) { static const char* n[kAxes] = { "X (frente)", "Y (lado)", "Z (altura)", "Giro X", "Giro Y", "Giro Z", "Escala" }; return n[std::clamp(a, 0, kAxes - 1)]; }
	constexpr float kPosSteps[3] = { 0.005f, 0.01f, 0.05f };
	constexpr float kRotSteps[3] = { 1.0f, 5.0f, 15.0f };
	constexpr float kScaSteps[3] = { 0.01f, 0.05f, 0.1f };

	struct State
	{
		float v[kMasks][kGen][kAxes];
		int mask = 0, gen = 0, posStep = 1, rotStep = 1;
		State() { for (auto& a : v) for (auto& b : a) { for (int i = 0; i < 6; ++i) b[i] = 0.0f; b[6] = 1.0f; } }
	};

	enum class Act { None, Mask, Gender, Dec, Inc, PosStep, RotStep, Save, Close, Panel };
	struct Hit { Act act = Act::None; int arg = 0; };
	struct R { float x = 0, y = 0, w = 0, h = 0; bool has(float px, float py) const { return px >= x && px <= x + w && py >= y && py <= y + h; } };

	struct PanelLayout
	{
		float s = 1.0f;
		R panel, title, mask[kMasks], gen[kGen], row[kAxes], dec[kAxes], inc[kAxes], posStep, rotStep, save, close;
	};

	inline PanelLayout Compute(float sw, float sh)
	{
		PanelLayout L;
		if (!(sw > 50.0f) || !(sh > 50.0f)) return L;
		const float s = std::clamp(sh / 720.0f, 0.5f, 2.0f); L.s = s;
		const float pad = 10 * s, w = 326 * s, x0 = 12 * s, y0 = 14 * s;
		float y = y0 + pad;
		L.title = { x0 + pad, y, w - 2 * pad, 24 * s }; y += 28 * s;
		const float mw = (w - 2 * pad - 5 * 4 * s) / 6.0f;
		for (int i = 0; i < kMasks; ++i) L.mask[i] = { x0 + pad + i * (mw + 4 * s), y, mw, 28 * s };
		y += 32 * s;
		const float gw = (w - 2 * pad - 6 * s) / 2.0f;
		for (int g = 0; g < kGen; ++g) L.gen[g] = { x0 + pad + g * (gw + 6 * s), y, gw, 28 * s };
		y += 34 * s;
		const float bw = 44 * s, rh = 28 * s;
		for (int a = 0; a < kAxes; ++a)
		{
			L.row[a] = { x0 + pad, y, w - 2 * pad, rh };
			L.inc[a] = { x0 + w - pad - bw, y, bw, rh };
			L.dec[a] = { x0 + w - pad - 2 * bw - 70 * s - 8 * s, y, bw, rh };
			y += rh + 3 * s;
		}
		y += 4 * s;
		const float hw = (w - 2 * pad - 6 * s) / 2.0f;
		L.posStep = { x0 + pad, y, hw, 28 * s }; L.rotStep = { x0 + pad + hw + 6 * s, y, hw, 28 * s }; y += 32 * s;
		L.save = { x0 + pad, y, hw, 32 * s }; L.close = { x0 + pad + hw + 6 * s, y, hw, 32 * s }; y += 32 * s;
		L.panel = { x0, y0, w, y + pad - y0 };
		return L;
	}

	inline Hit HitTest(const PanelLayout& L, float x, float y)
	{
		if (!(L.panel.w > 0) || !L.panel.has(x, y)) return {};
		for (int i = 0; i < kMasks; ++i) if (L.mask[i].has(x, y)) return { Act::Mask, i };
		for (int g = 0; g < kGen; ++g) if (L.gen[g].has(x, y)) return { Act::Gender, g };
		for (int a = 0; a < kAxes; ++a)
		{
			if (L.dec[a].has(x, y)) return { Act::Dec, a };
			if (L.inc[a].has(x, y)) return { Act::Inc, a };
		}
		if (L.posStep.has(x, y)) return { Act::PosStep, 0 };
		if (L.rotStep.has(x, y)) return { Act::RotStep, 0 };
		if (L.save.has(x, y))  return { Act::Save, 0 };
		if (L.close.has(x, y)) return { Act::Close, 0 };
		return { Act::Panel, 0 };
	}

	inline float Step(const State& st, int axis)
	{
		if (axis < 3) return kPosSteps[std::clamp(st.posStep, 0, 2)];
		if (axis < 6) return kRotSteps[std::clamp(st.rotStep, 0, 2)];
		return kScaSteps[std::clamp(st.posStep, 0, 2)];
	}
	inline float Round3(float v) { return std::round(v * 1000.0f) / 1000.0f; }

	inline std::string Nudge(State& st, int axis, int dir)
	{
		if (axis < 0 || axis >= kAxes) return {};
		float& v = st.v[std::clamp(st.mask, 0, kMasks - 1)][std::clamp(st.gen, 0, kGen - 1)][axis];
		const float d = (dir < 0 ? -1.0f : 1.0f) * Step(st, axis);
		v = axis < 3 ? std::clamp(Round3(v + d), -1.0f, 1.0f) : axis < 6 ? std::clamp(Round3(v + d), -360.0f, 360.0f) : std::clamp(Round3(v + d), 0.1f, 3.0f);
		char b[96]; std::snprintf(b, sizeof(b), "/mascaraajuste set %d %d %d %.4f", st.mask + 1, st.gen, axis, (double)v);
		return b;
	}
	// escolher mascara/sexo: o servidor poe a mascara na cabeca do admin para ele ver ("ver")
	inline std::string SelectMask(State& st, int m) { st.mask = std::clamp(m, 0, kMasks - 1); char b[48]; std::snprintf(b, sizeof(b), "/mascaraajuste ver %d", st.mask + 1); return b; }
	inline void SelectGen(State& st, int g) { st.gen = std::clamp(g, 0, kGen - 1); }
	inline const char* kSyncCmd = "/mascaraajuste sync";
	inline const char* kSaveCmd = "/mascaraajuste salvar";

	inline bool IsLine(const std::string& s) { return s.rfind("[MASCOFS]", 0) == 0; }
	inline bool ParseLine(const std::string& s, State& st)
	{
		if (!IsLine(s)) return false;
		int m = 0, g = 0; float v[kAxes];
		if (std::sscanf(s.c_str() + 9, " %d %d %f %f %f %f %f %f %f", &m, &g, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) == 9
			&& m >= 1 && m <= kMasks && g >= 0 && g < kGen)
			for (int i = 0; i < kAxes; ++i) if (std::isfinite(v[i])) st.v[m - 1][g][i] = v[i];
		return true;
	}
	inline std::string Fmt(int axis, float v) { char b[24]; std::snprintf(b, sizeof(b), axis < 3 ? "%.3f" : axis < 6 ? "%.1f" : "%.2f", (double)v); return b; }

	constexpr long kHoldDelayMs = 380, kHoldEveryMs = 90;
	struct Hold
	{
		bool on = false; Act act = Act::None; int arg = 0; long start = 0, last = 0;
		void begin(Act a, int g, long now) { on = (a == Act::Dec || a == Act::Inc); act = a; arg = g; start = last = now; }
		void end() { on = false; }
		bool due(long now) { if (!on || now - start < kHoldDelayMs || now - last < kHoldEveryMs) return false; last = now; return true; }
	};
}
