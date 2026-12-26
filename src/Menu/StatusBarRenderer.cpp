#include "Menu/StatusBarRenderer.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <format>
#include <string>

#include "CSEditor/Browser/BrowserWidgets.h"
#include "FeatureIssues.h"
#include "Features/Upscaling.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "IconsTabler.h"
#include "Menu.h"
#include "Menu/FeatureListRenderer.h"
#include "Menu/Fonts.h"
#include "Menu/MenuIcons.h"
#include "Menu/SettingsTabRenderer.h"
#include "Menu/ThemeManager.h"
#include "ShaderCache.h"
#include "State.h"
#include "Util.h"
#include "Utils/UI.h"

namespace
{
	using Constants = ThemeManager::Constants;

	/** @brief Where the row's items are laid out: its top-left and height, plus the x the next item starts at. */
	struct Row
	{
		float x;
		float top;
		float height;

		/** @brief Puts the cursor where an item of the given height starts, centred on the row. */
		void Place(float itemHeight) const { ImGui::SetCursorScreenPos(ImVec2(x, top + (height - itemHeight) * 0.5f)); }
		/** @brief Puts the cursor where a line of text starts so its ink is centred on the row. */
		void PlaceText() const { ImGui::SetCursorScreenPos(ImVec2(x, Util::CenterTextTopY(top, height))); }
		/** @brief Continues after the item just submitted. */
		void Advance(float gap) { x = ImGui::GetItemRectMax().x + gap; }
	};

	/** @brief A clickable status part: a glyph and a label in one colour, both centred on the row. */
	bool Segment(Row& row, const char* id, Icons::GlyphRef icon, const char* label, const ImVec4& color, const char* tooltip)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const ImVec2 iconSize = Icons::CalcGlyphSize(icon);
		const float labelWidth = ImGui::CalcTextSize(label).x;
		const float gap = Util::LabeledButtonGap(icon, label);
		const float height = ImGui::GetFrameHeight();
		row.Place(height);
		ImGui::PushID(id);
		const bool clicked = ImGui::InvisibleButton("##segment", ImVec2(iconSize.x + gap + labelWidth + style.FramePadding.x * 2.0f, height));
		const ImVec2 min = ImGui::GetItemRectMin();
		auto* drawList = ImGui::GetWindowDrawList();
		Util::DrawAnimatedButtonHighlight(ImRect(min, ImGui::GetItemRectMax()), ImGui::GetItemID(), ImGui::IsItemHovered(), ImGui::IsItemActive(), false, drawList);
		const ImU32 col = ImGui::GetColorU32(color);
		const float x = min.x + style.FramePadding.x;
		Icons::DrawCenteredGlyph(drawList, ImVec2(x, min.y), ImVec2(iconSize.x, height), icon, col);
		drawList->AddText(ImVec2(x + iconSize.x + gap, Util::CenterTextTopY(min.y, height)), col, label);
		ImGui::PopID();
		if (tooltip)
			Util::AddTooltip(tooltip);
		row.Advance(0.0f);
		return clicked;
	}

	/** @brief A plain status part: a glyph and a label in one colour. */
	void TextSegment(Row& row, Icons::GlyphRef icon, const char* label, const ImVec4& color)
	{
		row.Place(ImGui::GetTextLineHeight());
		ImGui::PushStyleColor(ImGuiCol_Text, color);
		Icons::Text(icon);
		row.Advance(ImGui::GetStyle().ItemSpacing.x);
		row.PlaceText();
		ImGui::TextUnformatted(label);
		ImGui::PopStyleColor();
		row.Advance(0.0f);
	}

	/** @brief An unsaved-changes part: a dot and a label in the unsaved colour, then a link. @return True when the link is clicked. */
	bool UnsavedSegment(Row& row, const char* id, const char* label, const char* link, const char* tooltip)
	{
		const ImVec4 unsavedColor = Util::Colors::GetUnsaved();
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		row.Place(ImGui::GetTextLineHeight());
		Util::DrawInlineIndicatorDot(ImGui::GetColorU32(unsavedColor), true);
		row.Advance(spacing);
		row.PlaceText();
		ImGui::TextColored(unsavedColor, "%s", label);
		row.Advance(spacing);
		row.PlaceText();
		const bool clicked = BrowserUI::Link(id, link);
		if (tooltip)
			Util::AddTooltip(tooltip);
		row.Advance(0.0f);
		return clicked;
	}

	std::string GetSwapChainText()
	{
		return I18n::GetSingleton()->Format("menu.footer.d3d12_swap_chain",
			{ { "status", globals::features::upscaling.d3d12SwapChainActive ? std::string(T("common.active", "Active")) : std::string(T("common.inactive", "Inactive")) } },
			"D3D12 Swap Chain: {status}");
	}

	/** @brief Shortcut hints against the right edge, when they fit. @return The x they start at, or `right` when left out. */
	float DrawShortcutHints(const Row& row, float right, float gap)
	{
		struct Hint
		{
			const char* key;
			const char* action;
		};
		const Hint hints[] = {
			{ "Ctrl+S", T("menu.status.hint_save", "Save") },
			{ "Ctrl+F", T("menu.status.hint_search", "Search") },
			{ "Esc", T("menu.status.hint_close", "Close") },
		};
		const float innerGap = ImGui::GetStyle().ItemInnerSpacing.x;
		float width = -gap;
		for (const auto& hint : hints)
			width += ImGui::CalcTextSize(hint.key).x + innerGap + ImGui::CalcTextSize(hint.action).x + gap;

		const float start = right - width;
		if (start < row.x + gap)
			return right;

		Row at{ start, row.top, row.height };
		for (const auto& hint : hints) {
			at.PlaceText();
			ImGui::TextUnformatted(hint.key);
			at.Advance(innerGap);
			at.PlaceText();
			Util::TextUnformattedDisabled(hint.action);
			at.Advance(gap);
		}
		return start;
	}
}

namespace StatusBarRenderer
{
	float GetHeight()
	{
		MenuFonts::FontRoleGuard fontGuard(Menu::FontRole::Subtext);
		return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
	}

	void Render(const std::vector<MenuShortcuts::Shortcut>& shortcuts)
	{
		auto* menu = globals::menu;
		auto* shaderCache = globals::shaderCache;
		if (!menu || !shaderCache)
			return;

		MenuFonts::FontRoleGuard fontGuard(Menu::FontRole::Subtext);
		ImGui::PushID("##StatusBar");
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const float right = origin.x + ImGui::GetContentRegionAvail().x;
		Row row{ origin.x, origin.y, ImGui::GetFrameHeight() };

		auto* i18n = I18n::GetSingleton();
		const float segmentGap = ImGui::GetStyle().ItemSpacing.x * Constants::STATUS_BAR_SEGMENT_GAP_SCALE;
		bool first = true;
		const auto nextSegment = [&]() {
			if (!first)
				row.x += segmentGap;
			first = false;
		};

		if (!shaderCache->IsEnabled()) {
			nextSegment();
			const auto text = i18n->Format("menu.status.effects_off", { { "key", Util::Input::KeyIdToString(menu->GetSettings().EffectToggleKey) } },
				"Effects are turned off. Press {key} to turn them back on.");
			TextSegment(row, Icons::TI(MenuIcons::kIssues), text.c_str(), Util::Colors::GetWarning());
		}

		if (FeatureIssues::HasFeatureIssues()) {
			nextSegment();
			const auto label = i18n->Format("menu.status.feature_issues",
				{ { "count", std::to_string(FeatureIssues::GetFeatureIssues().size()) } }, "Feature issues: {count}");
			if (Segment(row, "##StatusIssues", Icons::TI(MenuIcons::kIssues), label.c_str(), Util::Colors::GetError(),
					T("menu.status.open_issues_tooltip", "Open the Feature Issues page")))
				menu->SelectFeatureMenu(std::string(MenuPageIds::kIssues));
		}

		if (menu->HasUnsavedChanges()) {
			nextSegment();
			const auto tooltip = i18n->Format("menu.header.save_tooltip",
				{ { "shortcut", MenuShortcuts::GetHint(shortcuts, MenuShortcuts::Ids::kSave) } }, "Save settings ({shortcut})");
			if (UnsavedSegment(row, "##StatusSave", T("menu.status.unsaved", "Unsaved changes"), T("menu.status.save", "Save"), tooltip.c_str()))
				menu->SaveSettings();
		}

		if (SettingsTabRenderer::IsThemeDirty()) {
			nextSegment();
			if (UnsavedSegment(row, "##StatusTheme", T("menu.settings.theme_unsaved", "Unsaved theme changes"), T("menu.status.go_to_theme", "Go to Theme"), nullptr)) {
				SettingsTabRenderer::RequestThemesTab();
				menu->SelectFeatureMenu(std::string(MenuPageIds::kGeneral));
			}
		}

		if (shaderCache->IsCompiling()) {
			nextSegment();
			const std::unordered_map<std::string, std::string> args{ { "done", std::to_string(shaderCache->GetCompletedTasks()) }, { "total", std::to_string(shaderCache->GetTotalTasks()) } };
			const auto text = shaderCache->HasCompiledFromSource() ?
			                      i18n->Format("menu.status.compiling", args, "Compiling shaders {done}/{total}") :
			                      i18n->Format("menu.status.loading", args, "Loading shaders {done}/{total}");
			TextSegment(row, Icons::TI(ICON_TI_LOADER_2), text.c_str(), Util::Colors::GetInfo());
		}

		// Clicking shows or hides the in-game error message
		if (const auto failed = shaderCache->GetFailedTasks()) {
			nextSegment();
			const auto label = i18n->Format("menu.status.failed_shaders", { { "count", std::to_string(failed) } }, "Failed shaders: {count}");
			if (Segment(row, "##StatusFailed", Icons::TI(ICON_TI_CIRCLE_X), label.c_str(), Util::Colors::GetError(),
					T("menu.toggle_error_message_tooltip",
						"Hide or show the shader failure message. "
						"Your installation is broken and will likely see errors in game. "
						"Please double check you have updated all features and that your load order is correct. "
						"See the log for details.")))
				shaderCache->ToggleErrorMessages();
		}

		// Nothing needs attention: say so, so the left side is never empty
		if (first)
			TextSegment(row, Icons::TI(MenuIcons::kSave), T("menu.status.all_saved", "All changes saved"), ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));

		const float hintsLeft = DrawShortcutHints(row, right, segmentGap);

		// GPU, runtime and swap chain take whatever room is left between the two
		const std::string info = std::format("{}{}{} {}  ·  {}", globals::state->adapterDescription, globals::state->adapterDescription.empty() ? "" : "  ·  ",
			magic_enum::enum_name(REL::Module::GetRuntime()), Util::GetFormattedVersion(REL::Module::get().version()), GetSwapChainText());
		const float infoRight = hintsLeft < right ? hintsLeft - segmentGap : right;
		const float width = std::min(ImGui::CalcTextSize(info.c_str()).x, infoRight - (row.x + segmentGap));
		if (width >= ImGui::GetFontSize()) {
			row.x = infoRight - width;
			row.PlaceText();
			BrowserUI::EllipsizedText(info.c_str(), width, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		}

		// Reserves the row, which was laid out with absolute positions
		ImGui::SetCursorScreenPos(origin);
		ImGui::Dummy(ImVec2(0.0f, row.height));
		ImGui::PopID();
	}
}
