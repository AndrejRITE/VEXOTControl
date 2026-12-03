#include "HelpViewer.h"

#include "wx/html/htmlwin.h"
#include "wx/html/htmprint.h"
#include "wx/filename.h"
#include "wx/file.h"
#include "wx/srchctrl.h"
#include "wx/splitter.h"
#include "wx/stdpaths.h"
#include "wx/treectrl.h"
#include "wx/weakref.h"
#include "wx/regex.h"

#include <windows.h>

#include <algorithm>
#include <vector>

namespace
{
	struct Section
	{
		int level{ 2 };
		wxString anchor{}, title{}, textLower{};
	};

	auto DecodeEntities(wxString text) -> wxString
	{
		text.Replace("&nbsp;", " ");
		text.Replace("&lt;", "<");
		text.Replace("&gt;", ">");
		text.Replace("&quot;", "\"");
		text.Replace("&#39;", "'");
		text.Replace("&rarr;", wxString(L"\u2192"));
		text.Replace("&times;", wxString(L"\u00D7"));
		text.Replace("&plusmn;", wxString(L"\u00B1"));
		text.Replace("&deg;", wxString(L"\u00B0"));
		text.Replace("&micro;", wxString(L"\u00B5"));
		text.Replace("&ndash;", wxString(L"\u2013"));
		text.Replace("&mdash;", wxString(L"\u2014"));
		text.Replace("&amp;", "&");
		return text;
	}

	auto StripTags(const wxString& html) -> wxString
	{
		wxString text{};
		text.reserve(html.length());
		bool inTag = false;
		for (const auto ch : html)
		{
			if (ch == '<') { inTag = true; text += ' '; }
			else if (ch == '>') inTag = false;
			else if (!inTag) text += ch;
		}
		return DecodeEntities(text);
	}

	// Headings look like <h2><a name="id">Title</a></h2> (h2 and h3)
	// Comments removed (the guide's editing notes contain example headings)
	auto WithoutComments(const wxString& html) -> wxString
	{
		wxString result{};
		size_t pos = 0;
		while (pos < html.length())
		{
			const size_t open = html.find("<!--", pos);
			if (open == wxString::npos)
			{
				result += html.Mid(pos);
				break;
			}
			result += html.Mid(pos, open - pos);
			const size_t close = html.find("-->", open + 4);
			if (close == wxString::npos)
				break;
			pos = close + 3;
		}
		return result;
	}

	auto FindSections(const wxString& source) -> std::vector<Section>
	{
		const wxString html = WithoutComments(source);
		std::vector<Section> sections{};
		std::vector<size_t> starts{};

		wxRegEx heading("<h([23])[^>]*>[[:space:]]*<a name=\"([^\"]+)\"[^>]*>(.*?)</a>[[:space:]]*</h[23]>", wxRE_ADVANCED | wxRE_ICASE);
		if (!heading.IsValid())
			return sections;

		size_t offset = 0;
		wxString rest = html;
		while (heading.Matches(rest))
		{
			size_t start{}, length{};
			heading.GetMatch(&start, &length, 0);

			Section section{};
			section.level = heading.GetMatch(rest, 1) == "3" ? 3 : 2;
			section.anchor = heading.GetMatch(rest, 2);
			section.title = StripTags(heading.GetMatch(rest, 3)).Strip(wxString::both);
			sections.push_back(section);
			starts.push_back(offset + start);

			offset += start + length;
			rest = html.Mid(offset);
		}

		for (size_t i = 0; i < sections.size(); ++i)
		{
			const size_t end = i + 1 < starts.size() ? starts[i + 1] : html.length();
			sections[i].textLower = StripTags(html.Mid(starts[i], end - starts[i])).Lower();
		}
		return sections;
	}

	auto CountOccurrences(const wxString& text, const wxString& what) -> int
	{
		if (what.IsEmpty())
			return 0;
		int count = 0;
		for (size_t pos = text.find(what); pos != wxString::npos; pos = text.find(what, pos + what.length()))
			++count;
		return count;
	}

	// The guide is written with light colours; dark mode swaps them.
	auto ApplyColours(wxString html, bool dark) -> wxString
	{
		if (dark)
		{
			const std::pair<const char*, const char*> swaps[] =
			{
				{ "#1F4E79", "#8CC8FF" }, // headings
				{ "#E6EEF7", "#2E3A48" }, // table header
				{ "#FFF4D6", "#4A3F22" }, // note
				{ "#E7F5EA", "#23412C" }, // tip
				{ "#FDE7E7", "#4D2626" }, // warning
				{ "#F2F2F2", "#33363B" }, // key / code cells
				{ "#C9D3DE", "#4A525C" }, // borders
				{ "#5A6270", "#AEB6C2" }, // muted text
				{ "bgcolor=\"#FFFFFF\"", "bgcolor=\"#2A2D32\"" } // table cells
			};
			for (const auto& [light, darkColour] : swaps)
				html.Replace(light, darkColour);
		}

		const wxString body = dark
			? "<body bgcolor=\"#24262A\" text=\"#E6E8EC\" link=\"#7FC1FF\">"
			: "<body bgcolor=\"#FFFFFF\" text=\"#1E2228\" link=\"#0B63B6\">";
		html.Replace("<body>", body, false);
		return html;
	}

	// Makes the anchor jump public
	class GuideHtmlWindow final : public wxHtmlWindow
	{
	public:
		using wxHtmlWindow::wxHtmlWindow;
		using wxHtmlWindow::ScrollToAnchor;
	};

	class HelpFrame;
	wxWeakRef<HelpFrame> g_HelpFrame{};

	class HelpFrame final : public wxFrame
	{
	public:
		HelpFrame(wxWindow* parent, bool darkMode)
			: wxFrame(parent, wxID_ANY, "VEXOTControl User Guide", wxDefaultPosition, wxDefaultSize, wxDEFAULT_FRAME_STYLE),
			m_Dark(darkMode)
		{
			m_Source = UserGuide::LoadHtml();
			if (m_Source.IsEmpty())
				m_Source = "<html><body><h2>The user guide is missing</h2><p>This build of VEXOTControl doesn't contain the user guide.</p></body></html>";

			m_Sections = FindSections(m_Source);

			const wxColour window = m_Dark ? wxColour(50, 52, 56) : wxColour(240, 241, 243);
			const wxColour text = m_Dark ? wxColour(230, 232, 236) : wxColour(30, 34, 40);
			SetBackgroundColour(window);

			auto* root = new wxPanel(this);
			root->SetBackgroundColour(window);
			auto* sizer = new wxBoxSizer(wxVERTICAL);

			/* Toolbar row */
			auto* bar = new wxBoxSizer(wxHORIZONTAL);
			m_Search = new wxSearchCtrl(root, wxID_ANY, wxEmptyString, wxDefaultPosition, FromDIP(wxSize(260, -1)), wxTE_PROCESS_ENTER);
			m_Search->SetDescriptiveText("Search the guide");
			m_Search->ShowCancelButton(true);
			bar->Add(m_Search, 0, wxALIGN_CENTER_VERTICAL);

			m_SearchInfo = new wxStaticText(root, wxID_ANY, wxEmptyString);
			m_SearchInfo->SetForegroundColour(m_Dark ? wxColour(170, 175, 182) : wxColour(95, 100, 110));
			bar->Add(m_SearchInfo, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(10));

			auto addButton = [&](const wxString& label, const wxString& tip, auto handler)
				{
					auto* button = new wxButton(root, wxID_ANY, label, wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
					button->SetToolTip(tip);
					button->Bind(wxEVT_BUTTON, handler);
					bar->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));
				};
			addButton(" A- ", "Smaller text", [this](wxCommandEvent&) { ChangeTextSize(-1); });
			addButton(" A+ ", "Larger text", [this](wxCommandEvent&) { ChangeTextSize(+1); });
			addButton("Print...", "Print the whole guide", [this](wxCommandEvent&) { Print(); });
			addButton("Open in browser", "Open a copy of the guide in your web browser (works offline)", [this](wxCommandEvent&) { OpenInBrowser(); });

			sizer->Add(bar, 0, wxEXPAND | wxALL, FromDIP(8));

			/* Contents | page */
			auto* splitter = new wxSplitterWindow(root, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_LIVE_UPDATE | wxSP_THIN_SASH);
			splitter->SetMinimumPaneSize(FromDIP(140));

			m_Tree = new wxTreeCtrl(splitter, wxID_ANY, wxDefaultPosition, wxDefaultSize,
				wxTR_HAS_BUTTONS | wxTR_HIDE_ROOT | wxTR_LINES_AT_ROOT | wxTR_SINGLE | wxTR_FULL_ROW_HIGHLIGHT | wxTR_NO_LINES);
			m_Tree->SetBackgroundColour(m_Dark ? wxColour(36, 38, 42) : wxColour(250, 250, 251));
			m_Tree->SetForegroundColour(text);

			m_Html = new GuideHtmlWindow(splitter, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxHW_SCROLLBAR_AUTO);
			m_Html->SetBorders(FromDIP(14));

			splitter->SplitVertically(m_Tree, m_Html, FromDIP(260));
			splitter->SetSashGravity(0.0);
			sizer->Add(splitter, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(8));

			root->SetSizer(sizer);

			m_Search->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { FillTree(); });
			m_Search->Bind(wxEVT_SEARCHCTRL_SEARCH_BTN, [this](wxCommandEvent&) { OpenFirstMatch(); });
			m_Search->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { OpenFirstMatch(); });
			m_Search->Bind(wxEVT_SEARCHCTRL_CANCEL_BTN, [this](wxCommandEvent&) { m_Search->Clear(); FillTree(); });
			m_Tree->Bind(wxEVT_TREE_SEL_CHANGED, &HelpFrame::OnTreeSelection, this);
			m_Html->Bind(wxEVT_HTML_LINK_CLICKED, &HelpFrame::OnLink, this);

			// Esc closes, Ctrl+F searches
			wxAcceleratorEntry keys[2];
			keys[0].Set(wxACCEL_NORMAL, WXK_ESCAPE, wxID_CLOSE);
			keys[1].Set(wxACCEL_CTRL, 'F', wxID_FIND);
			SetAcceleratorTable(wxAcceleratorTable(2, keys));
			Bind(wxEVT_MENU, [this](wxCommandEvent&) { Close(); }, wxID_CLOSE);
			Bind(wxEVT_MENU, [this](wxCommandEvent&) { m_Search->SetFocus(); m_Search->SelectAll(); }, wxID_FIND);

			ApplyTextSize();
			m_Html->SetPage(ApplyColours(m_Source, m_Dark));
			FillTree();

			SetSize(FromDIP(wxSize(1100, 800)));
			CentreOnScreen();
		}

		void GoTo(const wxString& anchor)
		{
			if (anchor.IsEmpty())
				return;
			m_Html->ScrollToAnchor(anchor);
			SelectInTree(anchor);
		}

	private:
		void FillTree()
		{
			m_Updating = true;
			m_Tree->DeleteAllItems();
			const wxTreeItemId root = m_Tree->AddRoot("Guide");
			m_ItemAnchors.clear();

			const wxString query = m_Search->GetValue().Strip(wxString::both).Lower();

			if (query.IsEmpty())
			{
				wxTreeItemId lastTop{};
				for (const auto& section : m_Sections)
				{
					const wxTreeItemId parent = (section.level == 3 && lastTop.IsOk()) ? lastTop : root;
					const wxTreeItemId item = m_Tree->AppendItem(parent, section.title);
					m_ItemAnchors.emplace_back(item, section.anchor);
					if (section.level == 2)
						lastTop = item;
				}
				m_SearchInfo->SetLabel(wxEmptyString);
			}
			else
			{
				int sectionsFound = 0, total = 0;
				for (const auto& section : m_Sections)
				{
					const int count = CountOccurrences(section.textLower, query);
					if (count == 0)
						continue;
					++sectionsFound;
					total += count;
					const wxTreeItemId item = m_Tree->AppendItem(root, wxString::Format("%s  (%d)", section.title, count));
					m_ItemAnchors.emplace_back(item, section.anchor);
				}
				m_SearchInfo->SetLabel(sectionsFound == 0
					? wxString("Nothing found")
					: wxString::Format("Found in %d section%s - click one to read it", sectionsFound, sectionsFound == 1 ? "" : "s"));
			}

			m_Tree->ExpandAll();
			if (m_Tree->GetCount() > 0)
				m_Tree->ScrollTo(m_Tree->GetFirstVisibleItem());
			m_Updating = false;
		}

		void OpenFirstMatch()
		{
			if (!m_ItemAnchors.empty())
				m_Tree->SelectItem(m_ItemAnchors.front().first);
		}

		void SelectInTree(const wxString& anchor)
		{
			for (const auto& [item, itemAnchor] : m_ItemAnchors)
			{
				if (itemAnchor != anchor)
					continue;
				m_Updating = true;
				m_Tree->SelectItem(item);
				m_Tree->EnsureVisible(item);
				m_Updating = false;
				return;
			}
		}

		void OnTreeSelection(wxTreeEvent& evt)
		{
			if (m_Updating)
				return;
			for (const auto& [item, anchor] : m_ItemAnchors)
			{
				if (item == evt.GetItem())
				{
					m_Html->ScrollToAnchor(anchor);
					return;
				}
			}
		}

		void OnLink(wxHtmlLinkEvent& evt)
		{
			const wxString href = evt.GetLinkInfo().GetHref();
			if (href.StartsWith("#"))
			{
				GoTo(href.Mid(1));
				return;
			}
			wxLaunchDefaultBrowser(href);
		}

		void ChangeTextSize(int step)
		{
			m_TextSize = std::clamp(m_TextSize + step, 8, 18);
			const int y = m_Html->GetViewStart().y;
			ApplyTextSize();
			m_Html->SetPage(ApplyColours(m_Source, m_Dark));
			m_Html->Scroll(0, y);
		}

		void ApplyTextSize()
		{
			m_Html->SetStandardFonts(m_TextSize, "Segoe UI", "Consolas");
		}

		void Print()
		{
			wxHtmlEasyPrinting printer("VEXOTControl User Guide", this);
			printer.SetFonts("Segoe UI", "Consolas");
			printer.SetFooter("<p align=\"right\"><font size=\"2\">VEXOTControl User Guide - page @PAGENUM@ of @PAGESCNT@</font></p>");
			printer.PrintText(ApplyColours(m_Source, false));
		}

		void OpenInBrowser()
		{
			wxString html = ApplyColours(m_Source, false);
			html.Replace("</head>",
				"<style>body{font-family:'Segoe UI',sans-serif;max-width:60em;margin:2em auto;padding:0 1em;line-height:1.45}"
				"table{border-collapse:collapse}td,th{vertical-align:top}code,kbd{font-family:Consolas,monospace}</style></head>", false);

			const wxString path = wxFileName(wxStandardPaths::Get().GetTempDir(), "VEXOTControl_UserGuide.html").GetFullPath();
			wxFile file;
			const wxScopedCharBuffer utf8 = html.utf8_str();
			if (!file.Create(path, true) || !file.Write(utf8.data(), utf8.length()))
			{
				wxMessageBox("The guide couldn't be saved to\n" + path, "User Guide", wxOK | wxICON_WARNING, this);
				return;
			}
			file.Close();
			wxLaunchDefaultBrowser(wxFileName::FileNameToURL(wxFileName(path)));
		}

		bool m_Dark{ false };
		wxString m_Source{};
		std::vector<Section> m_Sections{};
		std::vector<std::pair<wxTreeItemId, wxString>> m_ItemAnchors{};
		bool m_Updating{ false };
		int m_TextSize{ 11 };

		wxSearchCtrl* m_Search{};
		wxStaticText* m_SearchInfo{};
		wxTreeCtrl* m_Tree{};
		GuideHtmlWindow* m_Html{};
	};
}

namespace UserGuide
{
	auto LoadHtml() -> wxString
	{
		// 1. Compiled into the executable
		if (HRSRC resource = ::FindResourceW(nullptr, L"USERGUIDE", MAKEINTRESOURCEW(10) /* RT_RCDATA */))
		{
			if (HGLOBAL handle = ::LoadResource(nullptr, resource))
			{
				const auto* data = static_cast<const char*>(::LockResource(handle));
				const DWORD size = ::SizeofResource(nullptr, resource);
				if (data && size > 0)
					return wxString::FromUTF8(data, size);
			}
		}

		// 2. Next to the executable or in the working folder (development)
		const wxString exeFolder = wxFileName(wxStandardPaths::Get().GetExecutablePath()).GetPath();
		for (const wxString& candidate : { exeFolder + "\\help\\UserGuide.html", wxGetCwd() + "\\help\\UserGuide.html" })
		{
			wxFile file;
			if (wxFileExists(candidate) && file.Open(candidate))
			{
				wxString text{};
				if (file.ReadAll(&text, wxConvUTF8))
					return text;
			}
		}
		return {};
	}

	void Show(wxWindow* parent, bool darkMode, const wxString& anchor)
	{
		if (!g_HelpFrame)
		{
			// Owned by the main window so it survives the window that opened it
			wxWindow* owner = wxTheApp ? wxTheApp->GetTopWindow() : nullptr;
			if (!owner)
				owner = parent;
			g_HelpFrame = new HelpFrame(owner, darkMode);
		}

		g_HelpFrame->Show();
		if (g_HelpFrame->IsIconized())
			g_HelpFrame->Iconize(false);
		g_HelpFrame->Raise();
		g_HelpFrame->GoTo(anchor);
	}
}
