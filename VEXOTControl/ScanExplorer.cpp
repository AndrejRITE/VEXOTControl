#include "ScanExplorer.h"

#include "cPreviewPanel.h"
#include "XRayLines.h"
#include "HelpViewer.h"
#include "AppLog.h"

#include "wx/dcbuffer.h"
#include "wx/dcmemory.h"
#include "wx/dirdlg.h"
#include "wx/filedlg.h"
#include "wx/filename.h"
#include "wx/imagpng.h"
#include "wx/graphics.h"
#include "wx/statline.h"
#include "wx/valnum.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <numeric>

#include <nlohmann/json.hpp>

namespace
{
	// Round-number ticks inside [lo, hi]
	std::vector<double> NiceTicks(double lo, double hi, int maxCount)
	{
		std::vector<double> ticks;
		if (!(hi > lo) || maxCount < 2)
			return ticks;

		const double raw = (hi - lo) / (maxCount - 1);
		const double exponent = std::floor(std::log10(raw));
		const double fraction = raw / std::pow(10.0, exponent);
		const double nice = fraction < 1.5 ? 1.0 : fraction < 3.0 ? 2.0 : fraction < 7.0 ? 5.0 : 10.0;
		const double step = nice * std::pow(10.0, exponent);

		for (double t = std::ceil(lo / step - 1e-9) * step; t <= hi + step * 1e-9 && ticks.size() < 50; t += step)
			ticks.push_back(std::abs(t) < step * 1e-9 ? 0.0 : t);
		return ticks;
	}

	wxString FormatTick(double value, double step)
	{
		const int decimals = step >= 1.0 ? 0 : std::clamp(static_cast<int>(std::ceil(-std::log10(step) - 1e-9)), 0, 4);
		return wxString::Format("%.*f", decimals, value);
	}

	// Perceptually uniform colour map (viridis), t in [0, 1]
	wxColour Viridis(double t)
	{
		static const unsigned char stops[][3] =
		{
			{ 68, 1, 84 }, { 72, 40, 120 }, { 62, 74, 137 }, { 49, 104, 142 }, { 38, 130, 142 },
			{ 31, 158, 137 }, { 53, 183, 121 }, { 109, 205, 89 }, { 180, 222, 44 }, { 253, 231, 37 }
		};
		constexpr int count = static_cast<int>(sizeof(stops) / sizeof(stops[0]));

		t = std::clamp(t, 0.0, 1.0) * (count - 1);
		const int i = std::min(static_cast<int>(t), count - 2);
		const double f = t - i;
		const auto mix = [&](int c) { return static_cast<unsigned char>(stops[i][c] + f * (stops[i + 1][c] - stops[i][c])); };
		return wxColour(mix(0), mix(1), mix(2));
	}

	// Typical SDD energy resolution (FWHM, keV) at energy E (keV)
	double DetectorFwhmKeV(double energyKeV)
	{
		return std::sqrt(0.06 * 0.06 + 0.0024 * std::max(0.0, energyKeV));
	}

	// "+0.000" rather than "-0.000" for values that round to zero
	double NoNegativeZero(double value, double resolution = 5e-4)
	{
		return std::abs(value) < resolution ? 0.0 : value;
	}

	wxString Mm(double value)
	{
		return wxString::Format("%+.3f mm", NoNegativeZero(value));
	}
}

/* ======================= Heatmap ======================= */

class HeatmapPanel final : public wxPanel
{
public:
	HeatmapPanel(ScanExplorerFrame* frame, wxWindow* parent)
		: wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxWANTS_CHARS), m_Frame(frame)
	{
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		SetDoubleBuffered(true);
		SetMinSize(FromDIP(wxSize(420, 260)));

		Bind(wxEVT_PAINT, &HeatmapPanel::OnPaint, this);
		Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { m_Image = wxBitmap(); Refresh(false); e.Skip(); });
		Bind(wxEVT_LEFT_DOWN, &HeatmapPanel::OnLeftDown, this);
		Bind(wxEVT_MOTION, &HeatmapPanel::OnMotion, this);
		Bind(wxEVT_LEFT_UP, &HeatmapPanel::OnLeftUp, this);
		Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) { m_Dragging = false; Refresh(false); });
		Bind(wxEVT_MOUSEWHEEL, &HeatmapPanel::OnWheel, this);
		Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent&) { ResetEnergyRange(); });

		SetToolTip("Drag across to choose an energy band. Click a row to show its spectrum. Wheel: zoom energy, double-click: reset.");
	}

	void SetScan(const ScanData::Scan* scan, bool resetRange)
	{
		m_Scan = scan;
		m_RowOrder.clear();

		if (m_Scan)
		{
			m_RowOrder.resize(m_Scan->points.size());
			std::iota(m_RowOrder.begin(), m_RowOrder.end(), 0);
			// Highest position at the top
			std::stable_sort(m_RowOrder.begin(), m_RowOrder.end(), [this](int a, int b)
				{
					return m_Scan->points[a].position > m_Scan->points[b].position;
				});
		}

		if (resetRange || !(m_EnergyMax > m_EnergyMin))
			ResetEnergyRange(false);

		m_Image = wxBitmap();
		Refresh(false);
	}

	void SetBand(double from, double to) { m_BandFrom = from; m_BandTo = to; Refresh(false); }
	double GetEnergyMax() const { return m_EnergyMax; }
	void SetSelected(int pointIndex) { m_Selected = pointIndex; Refresh(false); }

	void ResetEnergyRange(bool refresh = true)
	{
		m_EnergyMin = 0.0;
		m_EnergyMax = DefaultEnergyMax();
		m_Image = wxBitmap();
		if (refresh)
			Refresh(false);
	}

private:
	// Up to where the summed spectrum holds 99.5 % of its counts, plus margin
	double DefaultEnergyMax() const
	{
		if (!m_Scan || m_Scan->points.empty())
			return 10.0;

		const auto& first = m_Scan->points.front();
		std::vector<double> sum(first.counts.size(), 0.0);
		double total = 0.0;
		for (const auto& point : m_Scan->points)
			for (std::size_t i = 0; i < std::min(sum.size(), point.counts.size()); ++i)
			{
				sum[i] += point.counts[i];
				total += point.counts[i];
			}

		if (total <= 0.0)
			return first.MaxEnergyKeV();

		double running = 0.0;
		std::size_t cut = sum.size() - 1;
		for (std::size_t i = 0; i < sum.size(); ++i)
		{
			running += sum[i];
			if (running >= 0.995 * total)
			{
				cut = i;
				break;
			}
		}

		return std::clamp(cut * first.binKeV * 1.15, std::min(2.0, first.MaxEnergyKeV()), first.MaxEnergyKeV());
	}

	wxRect PlotRect() const
	{
		const wxSize size = GetClientSize();
		const int left = FromDIP(64), right = FromDIP(10), top = FromDIP(8), bottom = FromDIP(44);
		return wxRect(left, top, std::max(10, size.x - left - right), std::max(10, size.y - top - bottom));
	}

	double XToEnergy(int x) const
	{
		const wxRect plot = PlotRect();
		return m_EnergyMin + (x - plot.x) / static_cast<double>(plot.width) * (m_EnergyMax - m_EnergyMin);
	}

	int EnergyToX(double energy) const
	{
		const wxRect plot = PlotRect();
		return plot.x + static_cast<int>(std::lround((energy - m_EnergyMin) / (m_EnergyMax - m_EnergyMin) * plot.width));
	}

	int RowAtY(int y) const
	{
		const wxRect plot = PlotRect();
		if (m_RowOrder.empty() || y < plot.y || y >= plot.GetBottom())
			return -1;
		const int row = static_cast<int>((y - plot.y) / (plot.height / static_cast<double>(m_RowOrder.size())));
		return m_RowOrder[std::clamp(row, 0, static_cast<int>(m_RowOrder.size()) - 1)];
	}

	void BuildImage()
	{
		const wxRect plot = PlotRect();
		if (!m_Scan || m_Scan->points.empty() || plot.width < 2 || plot.height < 2)
			return;

		const int rows = static_cast<int>(m_RowOrder.size());

		// Per row and pixel column: the highest count rate among the
		// channels in that column (keeps narrow peaks visible).
		std::vector<double> values(static_cast<std::size_t>(rows) * plot.width, 0.0);
		double maxValue = 0.0;

		for (int r = 0; r < rows; ++r)
		{
			const auto& point = m_Scan->points[m_RowOrder[r]];
			const double seconds = point.NormalisationSeconds();
			const double bin = point.binKeV;
			const int channels = static_cast<int>(point.counts.size());

			for (int c = 0; c < plot.width; ++c)
			{
				const double e0 = m_EnergyMin + c / static_cast<double>(plot.width) * (m_EnergyMax - m_EnergyMin);
				const double e1 = m_EnergyMin + (c + 1) / static_cast<double>(plot.width) * (m_EnergyMax - m_EnergyMin);
				int i0 = static_cast<int>(std::floor(e0 / bin));
				int i1 = std::max(i0, static_cast<int>(std::ceil(e1 / bin)) - 1);
				i0 = std::clamp(i0, 0, channels - 1);
				i1 = std::clamp(i1, 0, channels - 1);

				unsigned long peak = 0;
				for (int i = i0; i <= i1; ++i)
					peak = std::max(peak, point.counts[static_cast<std::size_t>(i)]);

				const double v = std::log10(1.0 + peak / seconds);
				values[static_cast<std::size_t>(r) * plot.width + c] = v;
				maxValue = std::max(maxValue, v);
			}
		}

		wxImage image(plot.width, plot.height);
		unsigned char* rgb = image.GetData();

		for (int y = 0; y < plot.height; ++y)
		{
			const int r = std::min(rows - 1, static_cast<int>(y / (plot.height / static_cast<double>(rows))));
			for (int x = 0; x < plot.width; ++x)
			{
				const double v = maxValue > 0.0 ? values[static_cast<std::size_t>(r) * plot.width + x] / maxValue : 0.0;
				const wxColour colour = Viridis(v);
				unsigned char* px = rgb + (static_cast<std::size_t>(y) * plot.width + x) * 3;
				px[0] = colour.Red();
				px[1] = colour.Green();
				px[2] = colour.Blue();
			}
		}

		m_Image = wxBitmap(image);
		m_ImageMaxLog = maxValue;
	}

	void OnPaint(wxPaintEvent&)
	{
		wxBufferedPaintDC dc(this);
		const auto& pal = m_Frame->GetPalette();
		dc.SetBackground(wxBrush(pal.card));
		dc.Clear();

		const wxRect plot = PlotRect();

		if (!m_Scan || m_Scan->points.empty())
		{
			dc.SetTextForeground(pal.muted);
			dc.DrawLabel("No scan loaded - choose a measurement folder.", plot, wxALIGN_CENTER);
			return;
		}

		if (!m_Image.IsOk() || m_Image.GetWidth() != plot.width || m_Image.GetHeight() != plot.height)
			BuildImage();

		if (m_Image.IsOk())
			dc.DrawBitmap(m_Image, plot.x, plot.y);

		std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
		if (!gc)
			return;

		const int rows = static_cast<int>(m_RowOrder.size());
		const double rowHeight = plot.height / static_cast<double>(rows);

		// Energy band
		double bandFrom = m_BandFrom, bandTo = m_BandTo;
		if (m_Dragging)
		{
			bandFrom = std::min(XToEnergy(m_DragStart.x), XToEnergy(m_DragNow.x));
			bandTo = std::max(XToEnergy(m_DragStart.x), XToEnergy(m_DragNow.x));
		}

		if (bandTo > bandFrom)
		{
			const int x1 = std::clamp(EnergyToX(bandFrom), plot.x, plot.GetRight());
			const int x2 = std::clamp(EnergyToX(bandTo), plot.x, plot.GetRight());
			gc->SetPen(*wxTRANSPARENT_PEN);
			gc->SetBrush(wxBrush(wxColour(255, 255, 255, 45)));
			gc->DrawRectangle(x1, plot.y, std::max(1, x2 - x1), plot.height);
			gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(wxColour(255, 255, 255, 220), FromDIP(1.0))));
			gc->StrokeLine(x1, plot.y, x1, plot.GetBottom());
			gc->StrokeLine(x2, plot.y, x2, plot.GetBottom());
		}

		// Selected row
		for (int r = 0; r < rows; ++r)
		{
			if (m_RowOrder[r] != m_Selected)
				continue;
			gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(wxColour(255, 255, 255), FromDIP(1.5))));
			gc->SetBrush(*wxTRANSPARENT_BRUSH);
			gc->DrawRectangle(plot.x + 0.5, plot.y + r * rowHeight + 0.5, plot.width - 1.0, std::max(2.0, rowHeight - 1.0));
		}

		// Axes: positions on the left (thinned out), energy below
		gc->SetFont(GetFont(), pal.muted);
		const double labelHeight = GetTextExtent("0").GetHeight();
		const int every = std::max(1, static_cast<int>(std::ceil(labelHeight * 1.2 / rowHeight)));
		for (int r = 0; r < rows; r += every)
		{
			const wxString label = wxString::Format("%+.3f", NoNegativeZero(m_Scan->points[m_RowOrder[r]].position));
			wxDouble tw{}, th{};
			gc->GetTextExtent(label, &tw, &th);
			gc->DrawText(label, plot.x - tw - FromDIP(6), plot.y + (r + 0.5) * rowHeight - th / 2.0);
		}

		const int tickCount = std::clamp(plot.width / FromDIP(80), 3, 12);
		const auto ticks = NiceTicks(m_EnergyMin, m_EnergyMax, tickCount);
		const double step = ticks.size() > 1 ? ticks[1] - ticks[0] : 1.0;
		gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(pal.muted, 1.0)));
		for (const double t : ticks)
		{
			const int x = EnergyToX(t);
			gc->StrokeLine(x, plot.GetBottom() + 1, x, plot.GetBottom() + FromDIP(4));
			const wxString label = FormatTick(t, step);
			wxDouble tw{}, th{};
			gc->GetTextExtent(label, &tw, &th);
			gc->DrawText(label, x - tw / 2.0, plot.GetBottom() + FromDIP(5));
		}

		const wxString axisTitle = "Energy [keV]   (colour: log counts/s)";
		wxDouble tw{}, th{};
		gc->GetTextExtent(axisTitle, &tw, &th);
		gc->DrawText(axisTitle, plot.GetRight() - tw, plot.GetBottom() + FromDIP(5) + th);
	}

	void OnLeftDown(wxMouseEvent& evt)
	{
		SetFocus();
		if (!m_Scan || !PlotRect().Contains(evt.GetPosition()))
			return;
		m_DragStart = m_DragNow = evt.GetPosition();
		m_Pressed = true;
		m_Dragging = false;
		CaptureMouse();
	}

	void OnMotion(wxMouseEvent& evt)
	{
		if (!m_Pressed)
			return;
		m_DragNow = evt.GetPosition();
		if (std::abs(m_DragNow.x - m_DragStart.x) > FromDIP(4))
			m_Dragging = true;
		if (m_Dragging)
			Refresh(false);
	}

	void OnLeftUp(wxMouseEvent& evt)
	{
		if (!m_Pressed)
			return;
		m_Pressed = false;
		if (HasCapture())
			ReleaseMouse();

		if (m_Dragging)
		{
			m_Dragging = false;
			const double a = XToEnergy(m_DragStart.x), b = XToEnergy(evt.GetPosition().x);
			m_Frame->OnBandChangedFromHeatmap(std::max(0.0, std::min(a, b)), std::max(a, b));
		}
		else
		{
			const int point = RowAtY(evt.GetPosition().y);
			if (point >= 0)
				m_Frame->SelectPoint(point);
		}
		Refresh(false);
	}

	void OnWheel(wxMouseEvent& evt)
	{
		if (!m_Scan || m_Scan->points.empty())
			return;
		const double anchor = std::clamp(XToEnergy(evt.GetPosition().x), m_EnergyMin, m_EnergyMax);
		const double factor = evt.GetWheelRotation() > 0 ? 1.0 / 1.25 : 1.25;
		const double maxEnergy = m_Scan->points.front().MaxEnergyKeV();
		const double range = std::clamp((m_EnergyMax - m_EnergyMin) * factor, 0.2, maxEnergy);
		const double ratio = (anchor - m_EnergyMin) / (m_EnergyMax - m_EnergyMin);
		m_EnergyMin = std::clamp(anchor - ratio * range, 0.0, std::max(0.0, maxEnergy - range));
		m_EnergyMax = m_EnergyMin + range;
		m_Image = wxBitmap();
		Refresh(false);
	}

	ScanExplorerFrame* m_Frame{};
	const ScanData::Scan* m_Scan{};
	std::vector<int> m_RowOrder{};
	double m_EnergyMin{ 0.0 }, m_EnergyMax{ 10.0 };
	double m_BandFrom{ 0.0 }, m_BandTo{ 0.0 };
	int m_Selected{ -1 };
	wxBitmap m_Image{};
	double m_ImageMaxLog{ 0.0 };
	bool m_Pressed{ false }, m_Dragging{ false };
	wxPoint m_DragStart{}, m_DragNow{};
};

/* ======================= Profile ======================= */

class ProfilePanel final : public wxPanel
{
public:
	ProfilePanel(ScanExplorerFrame* frame, wxWindow* parent)
		: wxPanel(parent), m_Frame(frame)
	{
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		SetDoubleBuffered(true);
		SetMinSize(FromDIP(wxSize(320, 220)));
		Bind(wxEVT_PAINT, &ProfilePanel::OnPaint, this);
		Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { Refresh(false); e.Skip(); });
		Bind(wxEVT_LEFT_DOWN, &ProfilePanel::OnClick, this);
	}

	void SetData(const std::vector<double>* x, const std::vector<double>* y, const std::vector<double>* err,
		const GaussianFit::Result* fit, int selected, const wxString& xLabel, const wxString& yLabel)
	{
		m_X = x; m_Y = y; m_Err = err; m_Fit = fit; m_Selected = selected;
		m_XLabel = xLabel; m_YLabel = yLabel;
		Refresh(false);
	}

	bool HasData() const { return m_X && !m_X->empty(); }

	// Draws axes, points and fit into `area`. `s` scales every length (1 =
	// one DIP on screen); `highlightSelected` marks the selected point.
	void Draw(wxGraphicsContext* gc, const wxRect2DDouble& area, const ScanExplorerFrame::Palette& pal,
		const wxFont& font, double s, bool highlightSelected) const
	{
		const wxRect2DDouble plot = PlotRect(area, s);

		double x0, x1, y0, y1;
		Ranges(x0, x1, y0, y1);
		const auto sx = [&](double x) { return plot.m_x + (x - x0) / (x1 - x0) * plot.m_width; };
		const auto sy = [&](double y) { return plot.m_y + plot.m_height - (y - y0) / (y1 - y0) * plot.m_height; };
		const double bottom = plot.m_y + plot.m_height;
		const double right = plot.m_x + plot.m_width;

		// Grid and axes
		gc->SetFont(font, pal.muted);
		const auto xTicks = NiceTicks(x0, x1, std::clamp(static_cast<int>(plot.m_width / (70.0 * s)), 3, 10));
		const auto yTicks = NiceTicks(y0, y1, std::clamp(static_cast<int>(plot.m_height / (40.0 * s)), 3, 8));
		const double xStep = xTicks.size() > 1 ? xTicks[1] - xTicks[0] : 1.0;
		const double yStep = yTicks.size() > 1 ? yTicks[1] - yTicks[0] : 1.0;

		gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(pal.grid, std::max(1.0, s))));
		for (const double t : xTicks)
		{
			const double x = sx(t);
			gc->StrokeLine(x, plot.m_y, x, bottom);
			const wxString label = FormatTick(t, xStep);
			wxDouble tw{}, th{};
			gc->GetTextExtent(label, &tw, &th);
			gc->DrawText(label, x - tw / 2.0, bottom + 4.0 * s);
		}
		for (const double t : yTicks)
		{
			const double y = sy(t);
			gc->StrokeLine(plot.m_x, y, right, y);
			const wxString label = FormatTick(t, yStep);
			wxDouble tw{}, th{};
			gc->GetTextExtent(label, &tw, &th);
			gc->DrawText(label, plot.m_x - tw - 5.0 * s, y - th / 2.0);
		}

		{
			wxDouble tw{}, th{};
			gc->GetTextExtent(m_XLabel, &tw, &th);
			gc->DrawText(m_XLabel, plot.m_x + (plot.m_width - tw) / 2.0, bottom + 4.0 * s + th);
			gc->GetTextExtent(m_YLabel, &tw, &th);
			gc->DrawText(m_YLabel, area.m_x + 2.0 * s, plot.m_y + (plot.m_height + tw) / 2.0, M_PI / 2.0);
		}

		gc->PushState();
		gc->Clip(plot.m_x, plot.m_y, plot.m_width, plot.m_height);

		// Fitted curve and its centre
		if (m_Fit && m_Fit->sigma > 0.0 && std::isfinite(m_Fit->centre))
		{
			wxGraphicsPath path = gc->CreatePath();
			const int samples = 400;
			for (int i = 0; i <= samples; ++i)
			{
				const double x = x0 + (x1 - x0) * i / samples;
				const double px = sx(x), py = sy(m_Fit->Evaluate(x));
				if (i == 0) path.MoveToPoint(px, py); else path.AddLineToPoint(px, py);
			}
			gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(m_Fit->ok ? pal.fit : pal.warning, 2.0 * s)));
			gc->StrokePath(path);

			if (m_Fit->ok)
			{
				const double cx = sx(m_Fit->centre);
				gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(pal.fit, 1.0 * s, wxPENSTYLE_SHORT_DASH)));
				gc->StrokeLine(cx, plot.m_y, cx, bottom);
			}
		}

		// Points with error bars
		for (std::size_t i = 0; i < m_X->size(); ++i)
		{
			const double px = sx((*m_X)[i]);
			const double py = sy((*m_Y)[i]);
			const double e = (*m_Err)[i];

			gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(pal.point, 1.0 * s)));
			gc->StrokeLine(px, sy((*m_Y)[i] - e), px, sy((*m_Y)[i] + e));

			const bool selected = highlightSelected && static_cast<int>(i) == m_Selected;
			const double r = (selected ? 5.0 : 3.5) * s;
			gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(selected ? pal.text : pal.point, (selected ? 2.0 : 1.0) * s)));
			gc->SetBrush(wxBrush(selected ? pal.accent : pal.point));
			gc->DrawEllipse(px - r, py - r, 2 * r, 2 * r);
		}

		gc->PopState();
		gc->ResetClip();
		gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(pal.muted, std::max(1.0, s))));
		gc->SetBrush(*wxTRANSPARENT_BRUSH);
		gc->DrawRectangle(plot.m_x, plot.m_y, plot.m_width, plot.m_height);
	}

private:
	static wxRect2DDouble PlotRect(const wxRect2DDouble& area, double s)
	{
		const double left = 58.0 * s, right = 12.0 * s, top = 10.0 * s, bottom = 38.0 * s;
		return wxRect2DDouble(area.m_x + left, area.m_y + top,
			std::max(10.0, area.m_width - left - right), std::max(10.0, area.m_height - top - bottom));
	}

	double ScreenScale() const { return FromDIP(1000) / 1000.0; }

	wxRect2DDouble ScreenPlotRect() const
	{
		const wxSize size = GetClientSize();
		return PlotRect(wxRect2DDouble(0, 0, size.x, size.y), ScreenScale());
	}

	void Ranges(double& x0, double& x1, double& y0, double& y1) const
	{
		const auto [xmin, xmax] = std::minmax_element(m_X->begin(), m_X->end());
		x0 = *xmin; x1 = *xmax;
		if (!(x1 > x0)) { x0 -= 0.5; x1 += 0.5; }
		const double pad = (x1 - x0) * 0.04;
		x0 -= pad; x1 += pad;

		y0 = 0.0; y1 = 0.0;
		for (std::size_t i = 0; i < m_Y->size(); ++i)
		{
			y0 = std::min(y0, (*m_Y)[i] - (*m_Err)[i]);
			y1 = std::max(y1, (*m_Y)[i] + (*m_Err)[i]);
		}
		if (!(y1 > y0)) y1 = y0 + 1.0;
		y1 += (y1 - y0) * 0.08;
	}

	void OnPaint(wxPaintEvent&)
	{
		wxBufferedPaintDC dc(this);
		const auto& pal = m_Frame->GetPalette();
		dc.SetBackground(wxBrush(pal.card));
		dc.Clear();

		if (!HasData())
		{
			const wxRect2DDouble plot = ScreenPlotRect();
			dc.SetTextForeground(pal.muted);
			dc.DrawLabel("Choose an energy band to see its profile.",
				wxRect(static_cast<int>(plot.m_x), static_cast<int>(plot.m_y), static_cast<int>(plot.m_width), static_cast<int>(plot.m_height)),
				wxALIGN_CENTER);
			return;
		}

		std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
		if (!gc)
			return;

		const wxSize size = GetClientSize();
		Draw(gc.get(), wxRect2DDouble(0, 0, size.x, size.y), pal, GetFont(), ScreenScale(), true);
	}

	void OnClick(wxMouseEvent& evt)
	{
		if (!HasData())
			return;

		double x0, x1, y0, y1;
		Ranges(x0, x1, y0, y1);
		const wxRect2DDouble plot = ScreenPlotRect();

		int best = -1;
		double bestDistance = FromDIP(12.0);
		for (std::size_t i = 0; i < m_X->size(); ++i)
		{
			const double px = plot.m_x + ((*m_X)[i] - x0) / (x1 - x0) * plot.m_width;
			const double py = plot.m_y + plot.m_height - ((*m_Y)[i] - y0) / (y1 - y0) * plot.m_height;
			const double d = std::hypot(px - evt.GetX(), py - evt.GetY());
			if (d < bestDistance) { bestDistance = d; best = static_cast<int>(i); }
		}
		if (best >= 0)
			m_Frame->SelectPoint(best);
	}

	ScanExplorerFrame* m_Frame{};
	const std::vector<double>* m_X{}, * m_Y{}, * m_Err{};
	const GaussianFit::Result* m_Fit{};
	int m_Selected{ -1 };
	wxString m_XLabel{}, m_YLabel{};
};

/* ======================= Frame ======================= */

auto ScanExplorerFrame::MakePalette(bool dark) -> Palette
{
	return dark
		? Palette{ wxColour(70, 70, 70), wxColour(36, 38, 42), wxColour(230, 232, 236), wxColour(170, 175, 182),
			wxColour(255, 255, 255, 25), wxColour(72, 196, 255), wxColour(255, 193, 70), wxColour(120, 200, 255),
			wxColour(255, 130, 110), wxColour(90, 210, 130) }
		: Palette{ wxColour(230, 230, 230), wxColour(255, 255, 255), wxColour(30, 34, 40), wxColour(95, 100, 110),
			wxColour(0, 0, 0, 22), wxColour(0, 110, 200), wxColour(214, 120, 0), wxColour(30, 110, 200),
			wxColour(190, 40, 30), wxColour(20, 130, 60) };
}

ScanExplorerFrame::ScanExplorerFrame(wxWindow* parent, bool darkMode, MoveRequest moveRequest, const wxString& settingsFile)
	: wxFrame(parent, wxID_ANY, "Scan explorer", wxDefaultPosition, wxDefaultSize, wxDEFAULT_FRAME_STYLE | wxFRAME_FLOAT_ON_PARENT),
	m_MoveRequest(std::move(moveRequest)), m_Dark(darkMode), m_SettingsFile(settingsFile)
{
	m_Palette = MakePalette(m_Dark);
	LoadFavourites();

	SetBackgroundColour(m_Palette.window);
	BuildUi();

	wxAcceleratorEntry helpKey(wxACCEL_NORMAL, WXK_F1, wxID_HELP);
	SetAcceleratorTable(wxAcceleratorTable(1, &helpKey));
	Bind(wxEVT_MENU, [this](wxCommandEvent&) { UserGuide::Show(this, m_Dark, "scan-explorer"); }, wxID_HELP);

	m_FollowTimer.SetOwner(this);
	Bind(wxEVT_TIMER, &ScanExplorerFrame::OnFollowTimer, this, m_FollowTimer.GetId());
	m_FollowTimer.Start(2000);

	SetSize(FromDIP(wxSize(1250, 860)));

	SetIcon(logo_xpm);

	CentreOnParent();
}

void ScanExplorerFrame::BuildUi()
{
	auto* root = new wxPanel(this);
	root->SetBackgroundColour(m_Palette.window);
	auto* main = new wxBoxSizer(wxVERTICAL);
	const int gap = FromDIP(8);

	const auto muted = [&](wxWindow* parent, const wxString& text)
		{
			auto* label = new wxStaticText(parent, wxID_ANY, text);
			label->SetForegroundColour(m_Palette.muted);
			return label;
		};

	/* Folder and scan */
	{
		auto* row = new wxBoxSizer(wxHORIZONTAL);
		row->Add(muted(root, "Folder"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		m_FolderText = new wxTextCtrl(root, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
		row->Add(m_FolderText, 2, wxALIGN_CENTER_VERTICAL);
		auto* browse = new wxButton(root, wxID_ANY, "Open folder...");
		browse->Bind(wxEVT_BUTTON, &ScanExplorerFrame::OnBrowse, this);
		row->Add(browse, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));

		row->Add(muted(root, "Scan"), 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(12));
		m_ScanChoice = new wxChoice(root, wxID_ANY);
		m_ScanChoice->Bind(wxEVT_CHOICE, &ScanExplorerFrame::OnScanChoice, this);
		row->Add(m_ScanChoice, 1, wxALIGN_CENTER_VERTICAL);

		auto* reload = new wxButton(root, wxID_ANY, "Reload");
		reload->Bind(wxEVT_BUTTON, &ScanExplorerFrame::OnReload, this);
		row->Add(reload, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));

		m_FollowCheck = new wxCheckBox(root, wxID_ANY, "Follow new points");
		m_FollowCheck->SetValue(true);
		m_FollowCheck->SetToolTip("Load new points while a measurement is running, and switch to a newly started scan");
		row->Add(m_FollowCheck, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(12));

		auto* help = new wxButton(root, wxID_HELP, "Help");
		help->SetToolTip("How to read the heatmap and the fit (F1)");
		help->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { UserGuide::Show(this, m_Dark, "scan-explorer"); });
		row->Add(help, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(12));

		main->Add(row, 0, wxEXPAND | wxALL, gap);

		m_ScanInfoText = muted(root, wxEmptyString);
		main->Add(m_ScanInfoText, 0, wxLEFT | wxRIGHT, gap);
	}

	/* Heatmap | band, profile and fit */
	auto* middle = new wxBoxSizer(wxHORIZONTAL);
	{
		m_Heatmap = new HeatmapPanel(this, root);
		middle->Add(m_Heatmap, 3, wxEXPAND | wxRIGHT, gap);

		auto* side = new wxBoxSizer(wxVERTICAL);

		auto* bandRow = new wxFlexGridSizer(4, FromDIP(3), FromDIP(6));
		bandRow->AddGrowableCol(0, 1);
		bandRow->Add(muted(root, "Element line"));
		bandRow->Add(muted(root, "From (keV)"));
		bandRow->Add(muted(root, "To (keV)"));
		bandRow->AddSpacer(0);

		m_ElementChoice = new wxChoice(root, wxID_ANY);
		m_ElementChoice->Bind(wxEVT_CHOICE, &ScanExplorerFrame::OnElementChoice, this);
		m_ElementChoice->SetToolTip(L"Sets the band to the line energy plus/minus the detector resolution.\n\u2605 lines are your favorites; they are listed first.");

		const int buttonHeight = m_ElementChoice->GetBestSize().GetHeight();
		m_FavouriteButton = new wxButton(root, wxID_ANY, L"\u2606", wxDefaultPosition, wxSize(buttonHeight, buttonHeight), wxBU_EXACTFIT);
		m_FavouriteButton->Bind(wxEVT_BUTTON, &ScanExplorerFrame::OnToggleFavourite, this);
		m_FavouriteButton->Disable();

		auto* elementRow = new wxBoxSizer(wxHORIZONTAL);
		elementRow->Add(m_ElementChoice, 1, wxALIGN_CENTER_VERTICAL);
		elementRow->Add(m_FavouriteButton, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(3));
		bandRow->Add(elementRow, 1, wxEXPAND);

		const wxSize fieldSize(GetTextExtent("00.000").GetWidth() + FromDIP(16), -1);
		wxFloatingPointValidator<double> v1(3, nullptr), v2(3, nullptr);
		v1.SetMin(0.0); v1.SetMax(100.0); v2.SetMin(0.0); v2.SetMax(100.0);
		m_BandFromText = new wxTextCtrl(root, wxID_ANY, "0.000", wxDefaultPosition, fieldSize, wxTE_RIGHT | wxTE_PROCESS_ENTER, v1);
		m_BandToText = new wxTextCtrl(root, wxID_ANY, "0.000", wxDefaultPosition, fieldSize, wxTE_RIGHT | wxTE_PROCESS_ENTER, v2);
		m_BandFromText->Bind(wxEVT_TEXT_ENTER, &ScanExplorerFrame::OnBandFieldsEntered, this);
		m_BandToText->Bind(wxEVT_TEXT_ENTER, &ScanExplorerFrame::OnBandFieldsEntered, this);
		bandRow->Add(m_BandFromText);
		bandRow->Add(m_BandToText);

		m_NetCheck = new wxCheckBox(root, wxID_ANY, "Subtract background");
		m_NetCheck->SetValue(true);
		m_NetCheck->SetToolTip("Count only the peak: removes the continuum under the band, estimated from both sides of it");
		m_NetCheck->Bind(wxEVT_CHECKBOX, &ScanExplorerFrame::OnOptionChanged, this);
		bandRow->Add(m_NetCheck, 0, wxALIGN_CENTER_VERTICAL);

		side->Add(bandRow, 0, wxEXPAND | wxBOTTOM, gap);

		m_Profile = new ProfilePanel(this, root);
		side->Add(m_Profile, 1, wxEXPAND | wxBOTTOM, gap);

		m_ResultText = new wxStaticText(root, wxID_ANY, wxEmptyString);
		{
			wxFont font = m_ResultText->GetFont();
			font.MakeBold();
			font.SetPointSize(font.GetPointSize() + 1);
			m_ResultText->SetFont(font);
		}
		m_ResultText->SetForegroundColour(m_Palette.text);
		side->Add(m_ResultText, 0, wxEXPAND);

		m_ResultNote = muted(root, wxEmptyString);
		side->Add(m_ResultNote, 0, wxEXPAND | wxTOP, FromDIP(2));

		m_MoveButton = new wxButton(root, wxID_ANY, "Move to fitted centre", wxDefaultPosition, FromDIP(wxSize(-1, 32)));
		m_MoveButton->Bind(wxEVT_BUTTON, &ScanExplorerFrame::OnMove, this);
		m_MoveButton->Disable();

		m_SaveReportButton = new wxButton(root, wxID_ANY, "Save report...", wxDefaultPosition, FromDIP(wxSize(-1, 32)));
		m_SaveReportButton->SetToolTip("Save the profile, its fit and the scan details as an image for printing or a report");
		m_SaveReportButton->Bind(wxEVT_BUTTON, &ScanExplorerFrame::OnSaveReport, this);
		m_SaveReportButton->Disable();

		auto* buttonRow = new wxBoxSizer(wxHORIZONTAL);
		buttonRow->Add(m_SaveReportButton, 0, wxRIGHT, gap);
		buttonRow->Add(m_MoveButton, 1);
		side->Add(buttonRow, 0, wxEXPAND | wxTOP, gap);

		middle->Add(side, 2, wxEXPAND);
	}
	main->Add(middle, 3, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, gap);

	/* Spectrum of the selected point (same plot as the main window) */
	{
		auto* spectrumSizer = new wxBoxSizer(wxVERTICAL);
		m_Spectrum = new cPreviewPanel(root, spectrumSizer, std::make_unique<PreviewPanelVariables::InputPreviewPanelArgs>());
		m_Spectrum->SetBackgroundColor(m_Palette.window);
		m_Spectrum->SetCursorOverlayActive(true);
		main->Add(spectrumSizer, 2, wxEXPAND | wxALL, FromDIP(2));
	}

	root->SetSizer(main);

	for (wxWindow* w : { static_cast<wxWindow*>(m_ScanInfoText), static_cast<wxWindow*>(m_ResultNote) })
		w->SetForegroundColour(m_Palette.muted);
}

auto ScanExplorerFrame::AxisLabel() const -> wxString
{
	return m_Scan.axisName.empty() ? wxString("Stage position (mm)") : wxString::FromUTF8(m_Scan.axisName) + " (mm)";
}

void ScanExplorerFrame::OpenFolder(const wxString& folder)
{
	m_Folder = folder;
	m_FolderText->SetValue(folder);
	m_Scan = ScanData::Scan{};
	RefreshScanList(false);
	LoadSelectedScan();
}

void ScanExplorerFrame::RefreshScanList(bool keepSelection)
{
	const std::string previous = (keepSelection && m_ScanChoice->GetSelection() >= 0 && m_ScanChoice->GetSelection() < static_cast<int>(m_Scans.size()))
		? m_Scans[m_ScanChoice->GetSelection()].key : std::string{};

	m_Scans = ScanData::FindScans(std::filesystem::path(m_Folder.ToStdWstring()));

	m_ScanChoice->Clear();
	int select = m_Scans.empty() ? -1 : 0; // newest
	for (std::size_t i = 0; i < m_Scans.size(); ++i)
	{
		m_ScanChoice->Append(wxString::Format("%s  (%d points)", wxString::FromUTF8(ScanData::DescribeKey(m_Scans[i].key)), m_Scans[i].pointCount));
		if (!previous.empty() && m_Scans[i].key == previous)
			select = static_cast<int>(i);
	}
	if (select >= 0)
		m_ScanChoice->SetSelection(select);
}

void ScanExplorerFrame::LoadSelectedScan()
{
	m_Scan = ScanData::Scan{};
	m_SelectedPoint = -1;

	const int choice = m_ScanChoice->GetSelection();
	if (choice >= 0 && choice < static_cast<int>(m_Scans.size()))
	{
		std::string warnings{};
		ScanData::LoadScan(std::filesystem::path(m_Folder.ToStdWstring()), m_Scans[choice].key, m_Scan, &warnings);
		if (!warnings.empty())
			wxLogWarning("Some files of this scan could not be read:\n%s", wxString::FromUTF8(warnings));
	}

	FillElementChoice();
	m_Heatmap->SetScan(&m_Scan, true);

	if (!m_Scan.points.empty())
	{
		ChooseDefaultBand();
		m_SelectedPoint = m_ProfileY.empty() ? 0
			: static_cast<int>(std::max_element(m_ProfileY.begin(), m_ProfileY.end()) - m_ProfileY.begin());
		m_SpectrumRangePending = true;
	}

	UpdateEverything();
}

void ScanExplorerFrame::LoadNewPoints()
{
	const int choice = m_ScanChoice->GetSelection();
	if (choice < 0 || choice >= static_cast<int>(m_Scans.size()))
		return;

	const bool hadPoints = !m_Scan.points.empty();
	if (ScanData::LoadScan(std::filesystem::path(m_Folder.ToStdWstring()), m_Scans[choice].key, m_Scan, nullptr) <= 0)
		return;

	m_Heatmap->SetScan(&m_Scan, !hadPoints);
	if (!hadPoints)
		ChooseDefaultBand();
	m_SelectedPoint = static_cast<int>(m_Scan.points.size()) - 1; // follow the newest point
	UpdateEverything();

	m_Scans[choice].pointCount = static_cast<int>(m_Scan.points.size());
	m_ScanChoice->SetString(choice, wxString::Format("%s  (%d points)", wxString::FromUTF8(ScanData::DescribeKey(m_Scans[choice].key)), m_Scans[choice].pointCount));
}

// Favourite lines come first, then a divider and every line (favourites
// again, starred), so the few lines a user works with are at the top.
void ScanExplorerFrame::FillElementChoice(int selectLine)
{
	m_ElementLines.clear();
	m_ElementChoiceLines.clear();
	m_ElementChoice->Clear();

	const double maxEnergy = m_Scan.points.empty() ? 20.0 : m_Scan.points.front().MaxEnergyKeV();
	for (const auto& element : XRayLines::Table)
	{
		struct Line { double eV; const wchar_t* name; const char* ascii; };
		const Line lines[] =
		{
			{ element.kAlpha1, L"K\u03B1", "Ka" }, { element.kBeta1, L"K\u03B2", "Kb" },
			{ element.lAlpha1, L"L\u03B1", "La" }, { element.lBeta1, L"L\u03B2", "Lb" }
		};
		for (const auto& line : lines)
		{
			const double keV = line.eV / 1000.0;
			if (line.eV <= 0.0 || keV < 0.2 || keV > maxEnergy) // 0.2 keeps C K-alpha (0.277 keV)
				continue;
			const wxString label = wxString::Format("%s %s  (%.3f keV)", wxString::FromUTF8(element.symbol), wxString(line.name), keV);
			m_ElementLines.push_back({ label, keV, std::string(element.symbol) + " " + line.ascii });
		}
	}

	const auto append = [this](const wxString& text, int line)
		{
			m_ElementChoice->Append(text);
			m_ElementChoiceLines.push_back(line);
		};

	append("Custom band", ChoiceCustom);

	const wxString star(L"\u2605 ");
	bool anyFavourite = false;
	for (std::size_t i = 0; i < m_ElementLines.size(); ++i)
		if (m_Favourites.contains(m_ElementLines[i].key))
		{
			append(star + m_ElementLines[i].label, static_cast<int>(i));
			anyFavourite = true;
		}

	append(anyFavourite ? wxString(L"\u2500\u2500\u2500\u2500  All lines  \u2500\u2500\u2500\u2500")
		: wxString(L"\u2500\u2500  All lines (\u2606 adds a favorite)  \u2500\u2500"), ChoiceSeparator);

	int selection = 0;
	for (std::size_t i = 0; i < m_ElementLines.size(); ++i)
	{
		const bool favourite = m_Favourites.contains(m_ElementLines[i].key);
		if (static_cast<int>(i) == selectLine && (selection == 0))
		{
			// Prefer the entry in the favourites section
			for (std::size_t c = 0; c < m_ElementChoiceLines.size(); ++c)
				if (m_ElementChoiceLines[c] == selectLine) { selection = static_cast<int>(c); break; }
			if (selection == 0)
				selection = static_cast<int>(m_ElementChoiceLines.size());
		}
		append(favourite ? star + m_ElementLines[i].label : wxString("     ") + m_ElementLines[i].label, static_cast<int>(i));
	}

	m_ElementChoice->SetSelection(selection);
	m_LastElementChoice = selection;
	UpdateFavouriteButton();
}

auto ScanExplorerFrame::SelectedElementLine() const -> int
{
	const int choice = m_ElementChoice->GetSelection();
	if (choice < 0 || choice >= static_cast<int>(m_ElementChoiceLines.size()))
		return -1;
	return std::max(-1, m_ElementChoiceLines[choice]);
}

void ScanExplorerFrame::UpdateFavouriteButton()
{
	const int line = SelectedElementLine();
	const bool favourite = line >= 0 && m_Favourites.contains(m_ElementLines[line].key);

	m_FavouriteButton->Enable(line >= 0);
	m_FavouriteButton->SetLabel(favourite ? L"\u2605" : L"\u2606");
	m_FavouriteButton->SetToolTip(line < 0 ? wxString("Choose an element line to add it to your favorites")
		: favourite ? wxString("Remove this line from your favorites")
		: wxString("Add this line to your favorites (listed at the top)"));
}

void ScanExplorerFrame::OnToggleFavourite(wxCommandEvent&)
{
	const int line = SelectedElementLine();
	if (line < 0)
		return;

	const std::string& key = m_ElementLines[line].key;
	if (!m_Favourites.erase(key))
		m_Favourites.insert(key);

	SaveFavourites();
	FillElementChoice(line); // keeps the band: only the list changes
}

void ScanExplorerFrame::LoadFavourites()
{
	m_Favourites.clear();

	std::ifstream input(m_SettingsFile.ToStdWstring());
	if (!input.is_open())
		return;

	try
	{
		nlohmann::json j;
		input >> j;
		if (j.is_object() && j.contains("scan_explorer") && j["scan_explorer"].is_object())
		{
			const auto& lines = j["scan_explorer"]["favorite_lines"];
			if (lines.is_array())
				for (const auto& line : lines)
					if (line.is_string())
						m_Favourites.insert(line.get<std::string>());
		}
	}
	catch (const std::exception&)
	{
		// An unreadable settings file just means no favourites.
	}
}

void ScanExplorerFrame::SaveFavourites() const
{
	if (m_SettingsFile.IsEmpty())
		return;

	// Read-modify-write so every other setting in the file is kept.
	nlohmann::json j = nlohmann::json::object();
	{
		std::ifstream input(m_SettingsFile.ToStdWstring());
		if (input.is_open())
		{
			try
			{
				input >> j;
			}
			catch (const std::exception&)
			{
				AppLog::Error("ScanExplorer", "Settings file can't be parsed; favorite lines not saved.");
				return;
			}
		}
	}
	if (!j.is_object())
		j = nlohmann::json::object();
	if (!j.contains("scan_explorer") || !j["scan_explorer"].is_object())
		j["scan_explorer"] = nlohmann::json::object();

	j["scan_explorer"]["favorite_lines"] = std::vector<std::string>(m_Favourites.begin(), m_Favourites.end());

	std::string error{};
	if (!FileUtils::WriteFileAtomically(std::filesystem::path(m_SettingsFile.ToStdWstring()), j.dump(4), &error))
		AppLog::Error("ScanExplorer", "Saving favorite lines failed: " + error);
}

void ScanExplorerFrame::ChooseDefaultBand()
{
	// The strongest peak (above 0.5 keV) of all points together
	if (m_Scan.points.empty())
		return;

	const auto& first = m_Scan.points.front();
	std::vector<double> sum(first.counts.size(), 0.0);
	for (const auto& point : m_Scan.points)
		for (std::size_t i = 0; i < std::min(sum.size(), point.counts.size()); ++i)
			sum[i] += point.counts[i];

	const std::size_t start = static_cast<std::size_t>(std::ceil(0.5 / first.binKeV));
	if (start >= sum.size())
		return;
	const auto top = std::max_element(sum.begin() + start, sum.end());
	if (*top <= 0.0)
		return;

	const double energy = static_cast<double>(top - sum.begin()) * first.binKeV;
	const double half = DetectorFwhmKeV(energy);
	SetBand(std::max(0.0, energy - half), energy + half, false);
}

void ScanExplorerFrame::SetBand(double fromKeV, double toKeV, bool fromElementChoice)
{
	if (fromKeV > toKeV)
		std::swap(fromKeV, toKeV);

	m_BandFrom = fromKeV;
	m_BandTo = toKeV;
	m_BandFromText->ChangeValue(wxString::Format("%.3f", fromKeV));
	m_BandToText->ChangeValue(wxString::Format("%.3f", toKeV));

	if (!fromElementChoice)
	{
		m_ElementChoice->SetSelection(0);
		m_LastElementChoice = 0;
		UpdateFavouriteButton();
	}

	m_Heatmap->SetBand(fromKeV, toKeV);
	UpdateProfileAndFit();
	UpdateSpectrum();
	UpdateResultText();
}

void ScanExplorerFrame::OnBandChangedFromHeatmap(double fromKeV, double toKeV)
{
	if (toKeV - fromKeV < 0.01)
		return;
	SetBand(fromKeV, toKeV, false);
}

void ScanExplorerFrame::SelectPoint(int pointIndex)
{
	if (pointIndex < 0 || pointIndex >= static_cast<int>(m_Scan.points.size()))
		return;
	m_SelectedPoint = pointIndex;
	m_Heatmap->SetSelected(pointIndex);
	m_Profile->SetData(&m_ProfileX, &m_ProfileY, &m_ProfileError, &m_Fit, m_SelectedPoint, AxisLabel(),
		m_NetCheck->GetValue() ? "Net counts/s in band" : "Counts/s in band");
	UpdateSpectrum();
}

void ScanExplorerFrame::UpdateEverything()
{
	// Scan summary line
	if (m_Scan.points.empty())
	{
		m_ScanInfoText->SetLabel(m_Scans.empty() ? "No measurement scans (ktk_... files) in this folder." : "This scan has no readable points.");
	}
	else
	{
		const auto [minP, maxP] = std::minmax_element(m_Scan.points.begin(), m_Scan.points.end(),
			[](const auto& a, const auto& b) { return a.position < b.position; });
		wxString text = wxString::Format("%zu points from %s to %s", m_Scan.points.size(), Mm(minP->position), Mm(maxP->position));
		if (!m_Scan.axisName.empty())
			text += "  on " + wxString::FromUTF8(m_Scan.axisName);
		if (m_Scan.exposureS > 0.0)
			text += wxString::Format(", %.0f s per point", m_Scan.exposureS);
		if (m_Scan.plannedPoints > static_cast<int>(m_Scan.points.size()))
			text += wxString::Format("  (%d of %d done)", static_cast<int>(m_Scan.points.size()), m_Scan.plannedPoints);
		m_ScanInfoText->SetLabel(text);
	}

	m_Heatmap->SetSelected(m_SelectedPoint);
	UpdateProfileAndFit();
	UpdateSpectrum();
	UpdateResultText();
	m_ScanInfoText->GetParent()->Layout();
}

void ScanExplorerFrame::UpdateProfileAndFit()
{
	m_ProfileX.clear();
	m_ProfileY.clear();
	m_ProfileError.clear();
	m_Fit = GaussianFit::Result{};
	m_HasTotalCountsBest = false;

	if (!m_Scan.points.empty() && m_BandTo > m_BandFrom)
	{
		const bool net = m_NetCheck->GetValue();
		double bestTotal = -1.0;

		for (const auto& point : m_Scan.points)
		{
			const double seconds = point.NormalisationSeconds();
			const double gross = static_cast<double>(point.CountsBetween(m_BandFrom, m_BandTo));
			const double value = net ? point.NetCountsBetween(m_BandFrom, m_BandTo) : gross;

			m_ProfileX.push_back(point.position);
			m_ProfileY.push_back(value / seconds);
			m_ProfileError.push_back(std::sqrt(std::max(gross, 1.0)) / seconds); // Poisson error of the counts

			double total = 0.0;
			for (const auto c : point.counts) total += c;
			total /= seconds;
			if (total > bestTotal)
			{
				bestTotal = total;
				m_TotalCountsBestPosition = point.position;
				m_HasTotalCountsBest = true;
			}
		}

		m_Fit = GaussianFit::Fit(m_ProfileX, m_ProfileY, m_ProfileError);
	}

	m_Profile->SetData(&m_ProfileX, &m_ProfileY, &m_ProfileError, &m_Fit, m_SelectedPoint, AxisLabel(),
		m_NetCheck->GetValue() ? "Net counts/s in band" : "Counts/s in band");
}

void ScanExplorerFrame::UpdateSpectrum()
{
	if (m_SelectedPoint < 0 || m_SelectedPoint >= static_cast<int>(m_Scan.points.size()))
		return;

	const auto& point = m_Scan.points[m_SelectedPoint];
	unsigned long long sum = 0;
	for (const auto c : point.counts) sum += c;

	m_Spectrum->SetBinSize(point.binKeV);
	m_Spectrum->SetKETEKData(point.counts.data(), static_cast<unsigned long>(point.counts.size()), sum);
	if (m_SpectrumRangePending)
	{
		m_Spectrum->SetHardEnergyRange(0.0, m_Heatmap->GetEnergyMax());
		m_SpectrumRangePending = false;
	}

	std::vector<double> markers{};
	if (m_BandTo > m_BandFrom)
		markers = { m_BandFrom, m_BandTo };
	m_Spectrum->SetMarkersKeV(markers);
}

void ScanExplorerFrame::UpdateResultText()
{
	wxString result{}, note{};
	wxColour colour = m_Palette.text;
	bool canMove = false;

	if (m_ProfileX.empty())
	{
		result = "No profile yet";
		note = "Drag across the heatmap or choose an element line.";
	}
	else if (!m_Fit.ok)
	{
		result = "No fit: " + wxString::FromUTF8(m_Fit.message);
		colour = m_Palette.warning;
		const auto best = std::max_element(m_ProfileY.begin(), m_ProfileY.end()) - m_ProfileY.begin();
		note = "Highest single point: " + Mm(m_ProfileX[best]) + ".";
	}
	else
	{
		result = wxString::Format(L"Best position %s  \u00B1 %.3f   FWHM %.3f mm   R\u00B2 %.3f",
			Mm(m_Fit.centre), m_Fit.centreError, m_Fit.fwhm, m_Fit.rSquared);
		colour = m_Palette.good;

		const auto best = std::max_element(m_ProfileY.begin(), m_ProfileY.end()) - m_ProfileY.begin();
		note = "Highest single point " + Mm(m_ProfileX[best]);
		if (m_HasTotalCountsBest)
			note += ";  total counts (the measurement's own choice) would give " + Mm(m_TotalCountsBestPosition);
		note += ".";
		if (!m_Fit.message.empty())
			note += "\n" + wxString::FromUTF8(m_Fit.message);

		canMove = m_MoveRequest && m_Scan.axisNumber >= 0;
		if (m_Scan.axisNumber < 0)
			note += "\nThe scanned axis isn't recorded for this scan, so the stage can't be moved from here.";
	}

	m_ResultText->SetLabel(result);
	m_ResultText->SetForegroundColour(colour);
	m_ResultNote->SetLabel(note);
	m_ResultNote->Wrap(m_Profile->GetSize().GetWidth() > 0 ? m_Profile->GetSize().GetWidth() : FromDIP(420));

	m_MoveButton->Enable(canMove);
	m_SaveReportButton->Enable(!m_ProfileX.empty());
	m_MoveButton->SetLabel(canMove
		? wxString::Format("Move %s to %s", wxString::FromUTF8(m_Scan.axisName), Mm(m_Fit.centre))
		: wxString("Move to fitted centre"));

	m_ResultNote->GetParent()->Layout();
}

void ScanExplorerFrame::OnBrowse(wxCommandEvent&)
{
	wxDirDialog dialog(this, "Choose a measurement folder", m_Folder, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
	if (dialog.ShowModal() == wxID_OK)
		OpenFolder(dialog.GetPath());
}

void ScanExplorerFrame::OnReload(wxCommandEvent&)
{
	RefreshScanList(true);
	LoadSelectedScan();
}

void ScanExplorerFrame::OnScanChoice(wxCommandEvent&)
{
	LoadSelectedScan();
}

void ScanExplorerFrame::OnElementChoice(wxCommandEvent&)
{
	const int choice = m_ElementChoice->GetSelection();
	if (choice < 0 || choice >= static_cast<int>(m_ElementChoiceLines.size()))
		return;

	if (m_ElementChoiceLines[choice] == ChoiceSeparator)
	{
		// The divider isn't a choice: go back to what was selected.
		m_ElementChoice->SetSelection(m_LastElementChoice);
		return;
	}

	m_LastElementChoice = choice;
	UpdateFavouriteButton();

	const int line = m_ElementChoiceLines[choice];
	if (line < 0)
		return; // "Custom band": keep the current band

	const double energy = m_ElementLines[line].keV;
	const double half = DetectorFwhmKeV(energy);
	SetBand(std::max(0.0, energy - half), energy + half, true);
}

void ScanExplorerFrame::OnBandFieldsEntered(wxCommandEvent&)
{
	double from{}, to{};
	if (m_BandFromText->GetValue().ToDouble(&from) && m_BandToText->GetValue().ToDouble(&to) && std::abs(to - from) >= 0.01)
		SetBand(from, to, false);
}

void ScanExplorerFrame::OnOptionChanged(wxCommandEvent&)
{
	UpdateProfileAndFit();
	UpdateResultText();
}

void ScanExplorerFrame::OnMove(wxCommandEvent&)
{
	if (!m_Fit.ok || !m_MoveRequest || m_Scan.axisNumber < 0)
		return;

	const wxString axis = wxString::FromUTF8(m_Scan.axisName);
	if (wxMessageBox
	(
		wxString::Format("Move %s to %s (fitted centre of the selected band)?", axis, Mm(m_Fit.centre)),
		"Move stage", wxYES_NO | wxICON_QUESTION, this
	) != wxYES)
	{
		return;
	}

	wxString reason{};
	if (!m_MoveRequest(m_Scan.axisNumber, m_Fit.centre, reason))
		wxMessageBox(reason, "Move stage", wxOK | wxICON_INFORMATION, this);
}

/* ======================= Report ======================= */

auto ScanExplorerFrame::BandDescription() const -> wxString
{
	const wxString band = wxString::Format(L"%.3f \u2013 %.3f keV", m_BandFrom, m_BandTo);
	const int line = SelectedElementLine();
	if (line < 0)
		return "Custom band " + band;
	return m_ElementLines[line].label + ",  band " + band;
}

// A print-ready (white) image: title, the profile with its fit, and below
// it the result and everything needed to reproduce it.
auto ScanExplorerFrame::RenderReport() const -> wxBitmap
{
	const Palette pal = MakePalette(false);
	const double s = 2.5;            // drawing scale: 1 DIP on screen = s pixels
	const int width = 2000;
	const double margin = 34.0 * s;
	const double contentWidth = width - 2.0 * margin;
	const double plotHeight = 430.0 * s;

	const auto font = [](double px, bool bold = false)
		{
			wxFontInfo info(wxSize(0, std::max(6, static_cast<int>(std::lround(px)))));
			info.FaceName("Segoe UI");
			if (bold)
				info.Bold();
			return wxFont(info);
		};
	const wxFont titleFont = font(20.0 * s, true);
	const wxFont subtitleFont = font(12.0 * s);
	const wxFont resultFont = font(14.0 * s, true);
	const wxFont bodyFont = font(12.0 * s);
	const wxFont labelFont = font(12.0 * s, true);
	const wxFont footerFont = font(10.0 * s);

	/* Text content */
	const int lineIndex = SelectedElementLine();
	const wxString title = lineIndex >= 0
		? wxString::Format(L"Scan profile \u2013 %s", m_ElementLines[lineIndex].label)
		: wxString(L"Scan profile \u2013 custom energy band");

	wxString subtitle = "Scan " + wxString::FromUTF8(ScanData::DescribeKey(m_Scan.key));
	if (!m_Scan.axisName.empty())
		subtitle += L"   \u00B7   axis " + wxString::FromUTF8(m_Scan.axisName);
	subtitle += wxString::Format(L"   \u00B7   %zu points", m_Scan.points.size());

	wxString result{};
	wxColour resultColour = pal.text;
	if (m_Fit.ok)
	{
		result = wxString::Format(L"Best position %s  \u00B1 %.3f mm", Mm(m_Fit.centre), m_Fit.centreError);
		resultColour = pal.good;
	}
	else
	{
		result = "No fit: " + wxString::FromUTF8(m_Fit.message);
		resultColour = pal.warning;
	}

	std::vector<std::pair<wxString, wxString>> rows{};
	if (m_Fit.ok)
	{
		rows.emplace_back("Peak width (FWHM)", wxString::Format("%.3f mm", m_Fit.fwhm));
		rows.emplace_back(L"Fit quality (R\u00B2)", wxString::Format("%.3f", m_Fit.rSquared));
	}
	if (!m_ProfileY.empty())
	{
		const auto best = std::max_element(m_ProfileY.begin(), m_ProfileY.end()) - m_ProfileY.begin();
		rows.emplace_back("Highest single point", Mm(m_ProfileX[best]));
	}
	if (m_HasTotalCountsBest)
		rows.emplace_back("Total-counts maximum", Mm(m_TotalCountsBestPosition) + "   (position the measurement itself would pick)");
	rows.emplace_back("Energy band", BandDescription());
	rows.emplace_back("Signal", m_NetCheck->GetValue()
		? wxString("Net counts/s in the band (background under the peak subtracted)")
		: wxString("Counts/s in the band (no background subtraction)"));
	if (!m_Scan.points.empty())
	{
		const auto [minP, maxP] = std::minmax_element(m_Scan.points.begin(), m_Scan.points.end(),
			[](const auto& a, const auto& b) { return a.position < b.position; });
		wxString points = wxString::Format("%zu points from %s to %s", m_Scan.points.size(), Mm(minP->position), Mm(maxP->position));
		if (m_Scan.exposureS > 0.0)
			points += wxString::Format(", %.0f s per point", m_Scan.exposureS);
		if (m_Scan.plannedPoints > static_cast<int>(m_Scan.points.size()))
			points += wxString::Format("  (%d of %d planned)", static_cast<int>(m_Scan.points.size()), m_Scan.plannedPoints);
		rows.emplace_back("Scan points", points);
	}
	rows.emplace_back("Scanned axis", m_Scan.axisName.empty() ? wxString("not recorded") : wxString::FromUTF8(m_Scan.axisName));
	rows.emplace_back("Scan started", wxString::FromUTF8(ScanData::DescribeKey(m_Scan.key)));
	rows.emplace_back("Data folder", m_Folder);
	if (!m_Fit.message.empty() && m_Fit.ok)
		rows.emplace_back("Fit note", wxString::FromUTF8(m_Fit.message));

	const wxString footer = "Saved " + wxDateTime::Now().Format("%Y-%m-%d %H:%M:%S") +
		L"  \u00B7  VEXOTControl Scan explorer  \u00B7  error bars: Poisson error of the counts; curve: Gaussian fit";

	/* Measure the details block */
	std::unique_ptr<wxGraphicsContext> measure(wxGraphicsRenderer::GetDefaultRenderer()->CreateMeasuringContext());

	const auto textSize = [&](const wxString& text, const wxFont& f)
		{
			measure->SetFont(f, *wxBLACK);
			wxDouble w{}, h{};
			measure->GetTextExtent(text.IsEmpty() ? wxString("Ag") : text, &w, &h);
			return wxSize(static_cast<int>(std::ceil(w)), static_cast<int>(std::ceil(h)));
		};

	// Greedy word wrap; words longer than a line (paths) are split.
	const auto wrap = [&](const wxString& text, const wxFont& f, double maxWidth)
		{
			std::vector<wxString> lines{};
			wxString current{};
			const auto fits = [&](const wxString& t) { return textSize(t, f).GetWidth() <= maxWidth; };

			wxString word{};
			const auto flushWord = [&]()
				{
					if (word.IsEmpty())
						return;
					const wxString candidate = current.IsEmpty() ? word : current + " " + word;
					if (fits(candidate))
					{
						current = candidate;
					}
					else
					{
						if (!current.IsEmpty())
							lines.push_back(current);
						current.clear();
						for (const auto ch : word)
						{
							if (!current.IsEmpty() && !fits(current + ch))
							{
								lines.push_back(current);
								current.clear();
							}
							current += ch;
						}
					}
					word.clear();
				};

			for (const auto ch : text)
			{
				if (ch == ' ')
					flushWord();
				else
					word += ch;
			}
			flushWord();
			if (!current.IsEmpty() || lines.empty())
				lines.push_back(current);
			return lines;
		};

	double labelWidth = 0.0;
	for (const auto& row : rows)
		labelWidth = std::max(labelWidth, static_cast<double>(textSize(row.first, labelFont).GetWidth()));
	labelWidth += 16.0 * s;
	const double valueWidth = contentWidth - labelWidth;
	const double lineHeight = textSize("Ag", bodyFont).GetHeight() * 1.18;
	const double rowGap = 3.0 * s;

	std::vector<std::vector<wxString>> wrappedValues{};
	double rowsHeight = 0.0;
	for (const auto& row : rows)
	{
		wrappedValues.push_back(wrap(row.second, bodyFont, valueWidth));
		rowsHeight += wrappedValues.back().size() * lineHeight + rowGap;
	}

	const double titleHeight = textSize(title, titleFont).GetHeight();
	const double subtitleHeight = textSize(subtitle, subtitleFont).GetHeight();
	const auto footerLines = wrap(footer, footerFont, contentWidth);
	const double footerLineHeight = textSize("Ag", footerFont).GetHeight() * 1.15;
	const double resultHeight = textSize(result, resultFont).GetHeight();

	double y = margin;
	const double plotTop = y + titleHeight + 4.0 * s + subtitleHeight + 14.0 * s;
	const double resultTop = plotTop + plotHeight + 16.0 * s;
	const double rowsTop = resultTop + resultHeight + 12.0 * s;
	const double footerTop = rowsTop + rowsHeight + 14.0 * s;
	const int height = static_cast<int>(std::ceil(footerTop + footerLines.size() * footerLineHeight + margin));

	/* Draw */
	wxBitmap bitmap(width, height, 24);
	{
		wxMemoryDC dc(bitmap);
		dc.SetBackground(*wxWHITE_BRUSH);
		dc.Clear();

		std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
		if (!gc)
			return wxNullBitmap;
		gc->SetAntialiasMode(wxANTIALIAS_DEFAULT);

		gc->SetFont(titleFont, pal.text);
		gc->DrawText(title, margin, y);
		y += titleHeight + 4.0 * s;
		gc->SetFont(subtitleFont, pal.muted);
		gc->DrawText(subtitle, margin, y);

		m_Profile->Draw(gc.get(), wxRect2DDouble(margin, plotTop, contentWidth, plotHeight), pal, font(12.0 * s), s, false);

		gc->SetFont(resultFont, resultColour);
		gc->DrawText(result, margin, resultTop);

		// Thin rule between result and details
		gc->SetPen(gc->CreatePen(wxGraphicsPenInfo(wxColour(0, 0, 0, 40), 1.0 * s)));
		gc->StrokeLine(margin, rowsTop - 6.0 * s, margin + contentWidth, rowsTop - 6.0 * s);

		double rowY = rowsTop;
		for (std::size_t i = 0; i < rows.size(); ++i)
		{
			gc->SetFont(labelFont, pal.muted);
			gc->DrawText(rows[i].first, margin, rowY);
			gc->SetFont(bodyFont, pal.text);
			for (const auto& line : wrappedValues[i])
			{
				gc->DrawText(line, margin + labelWidth, rowY);
				rowY += lineHeight;
			}
			rowY += rowGap;
		}

		gc->SetFont(footerFont, pal.muted);
		double footerY = footerTop;
		for (const auto& line : footerLines)
		{
			gc->DrawText(line, margin, footerY);
			footerY += footerLineHeight;
		}
	}

	return bitmap;
}

void ScanExplorerFrame::OnSaveReport(wxCommandEvent&)
{
	if (m_ProfileX.empty() || !m_Profile->HasData())
		return;

	// Suggested name: scan key and element, e.g. ScanReport_2026-12-02_14H_30M_00S_Fe_Ka.png
	wxString name = "ScanReport_" + wxString::FromUTF8(m_Scan.key);
	if (const int line = SelectedElementLine(); line >= 0)
	{
		wxString key = wxString::FromUTF8(m_ElementLines[line].key);
		key.Replace(" ", "_");
		name += "_" + key;
	}
	else
	{
		name += wxString::Format("_%.3f-%.3fkeV", m_BandFrom, m_BandTo);
	}
	name += ".png";

	wxFileDialog dialog(this, "Save scan report", m_Folder, name, "PNG image (*.png)|*.png",
		wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
	if (dialog.ShowModal() != wxID_OK)
		return;

	wxBusyCursor busy;
	const wxBitmap bitmap = RenderReport();
	if (!bitmap.IsOk())
	{
		wxMessageBox("The report image could not be drawn.", "Save report", wxOK | wxICON_ERROR, this);
		return;
	}

	wxImage image = bitmap.ConvertToImage();
	// 250 dpi: prints about 20 cm wide, fitting an A4 or Letter page.
	image.SetOption(wxIMAGE_OPTION_RESOLUTIONUNIT, wxIMAGE_RESOLUTION_INCHES);
	image.SetOption(wxIMAGE_OPTION_RESOLUTIONX, 250);
	image.SetOption(wxIMAGE_OPTION_RESOLUTIONY, 250);

	if (!wxImage::FindHandler(wxBITMAP_TYPE_PNG))
		wxImage::AddHandler(new wxPNGHandler);

	wxString path = dialog.GetPath();
	if (!path.Lower().EndsWith(".png"))
		path += ".png";

	if (!image.SaveFile(path, wxBITMAP_TYPE_PNG))
	{
		wxMessageBox("Could not save " + path, "Save report", wxOK | wxICON_ERROR, this);
		return;
	}

	AppLog::Info("ScanExplorer", "Saved scan report " + path.utf8_string());
}

void ScanExplorerFrame::OnFollowTimer(wxTimerEvent&)
{
	if (!m_FollowCheck->GetValue() || m_Folder.IsEmpty() || !IsShown())
		return;

	// A newer scan started in this folder: switch to it
	const auto scans = ScanData::FindScans(std::filesystem::path(m_Folder.ToStdWstring()));
	if (!scans.empty() && (m_Scans.empty() || scans.front().key != m_Scans.front().key))
	{
		RefreshScanList(false);
		LoadSelectedScan();
		return;
	}

	LoadNewPoints();
}
