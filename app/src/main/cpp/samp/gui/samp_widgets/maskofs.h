#pragma once
#include <string>

// Painel de ajuste das mascaras ("/mascaraajuste" sem parametros). Mesmo esquema do CelOfsPanel (celofs.h). Logica em maskofs_logic.h.
class MaskOfsPanel : public Widget
{
public:
	MaskOfsPanel();
	static bool IsOpen();
	static void Open();
	static void Close();
	static void Toggle();
	static bool HandleRawTouch(int type, int num, int x, int y);   // true = consumido
	static bool OnServerLine(const std::string& msg);              // true = linha "[MASCOFS] ..." (nao vai ao chat)

	virtual void draw(ImGuiRenderer* renderer) override;
	virtual void touchEvent(const ImVec2& pos, TouchType type) override { (void)pos; (void)type; }
};
