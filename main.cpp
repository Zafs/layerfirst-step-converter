// SPDX-License-Identifier: MIT. Copyright (c) 2026 LayerFirst CAD Contributors.
// step_bridge.exe — Isolated dynamically linked OpenCASCADE (LGPL-2.1 + OCCT Exception) sidecar.
// Translates strictly across a subprocess boundary between ASCII .brep and ISO 10303-21 STEP (.step/.stp).
// The programs that use it never include OCCT headers or link OCCT libraries.

#include <Bnd_Box.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GeomAbs_CurveType.hxx>
#include <GeomAbs_SurfaceType.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <GProp_GProps.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <Interface_Static.hxx>
#include <NCollection_Sequence.hxx>
#include <Quantity_Color.hxx>
#include <Quantity_ColorRGBA.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <STEPControl_Controller.hxx>
#include <STEPControl_Reader.hxx>
#include <STEPControl_Writer.hxx>
#include <ShapeCustom.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_Shell.hxx>
#include <ShapeFix_Solid.hxx>
#include <TCollection_AsciiString.hxx>
#include <TCollection_ExtendedString.hxx>
#include <TDF_Label.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopoDS.hxx>
#include <Precision.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <XCAFApp_Application.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_LengthUnit.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <gp_Pnt.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include <nlohmann/json.hpp>
#include <stl2step/stl2step.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace
{

std::string ToUtf8(const TCollection_ExtendedString& ext)
{
    const int len = ext.LengthOfCString();
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    Standard_PCharacter ptr = out.data();
    ext.ToUTF8CString(ptr);
    // Trim trailing NULs or whitespace
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

std::string LabelName(const TDF_Label& label)
{
    occ::handle<TDataStd_Name> nameAttr;
    if (label.FindAttribute(TDataStd_Name::GetID(), nameAttr) && !nameAttr.IsNull())
    {
        std::string s = ToUtf8(nameAttr->Get());
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        // XCAF names unnamed instances after their label entry, such as "=>[0:1:1:3]". That is not a user-facing name.
        if (s.rfind("=>[", 0) == 0) return {};
        return s;
    }
    return {};
}

bool HexToColor(const std::string& hex, Quantity_Color& out)
{
    if (hex.size() != 7 || hex[0] != '#' || hex.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) return false;
    const auto at = [&](size_t i) { return std::stoi(hex.substr(i, 2), nullptr, 16) / 255.0; };
    out = Quantity_Color(at(1), at(3), at(5), Quantity_TOC_sRGB);
    return true;
}

std::string ColorToHex(const Quantity_Color& col)
{
    // Convert linear OCCT RGB to sRGB hex
    double r = 0.0, g = 0.0, b = 0.0;
    col.Values(r, g, b, Quantity_TOC_sRGB);
    auto clamp255 = [](double v) -> int {
        int iv = static_cast<int>(std::round(std::max(0.0, std::min(1.0, v)) * 255.0));
        return std::max(0, std::min(255, iv));
    };
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", clamp255(r), clamp255(g), clamp255(b));
    return buf;
}

bool TryGetLabelColorHex(const occ::handle<XCAFDoc_ColorTool>& colorTool, const TDF_Label& label, std::string& outHex)
{
    if (colorTool.IsNull() || label.IsNull()) return false;
    Quantity_Color col;
    if (colorTool->GetColor(label, XCAFDoc_ColorSurf, col) ||
        colorTool->GetColor(label, XCAFDoc_ColorGen, col) ||
        colorTool->GetColor(label, XCAFDoc_ColorCurv, col))
    {
        outHex = ColorToHex(col);
        return true;
    }
    return false;
}

bool TryGetShapeColorHex(const occ::handle<XCAFDoc_ColorTool>& colorTool, const TopoDS_Shape& shape, std::string& outHex)
{
    if (colorTool.IsNull() || shape.IsNull()) return false;
    Quantity_Color col;
    if (colorTool->GetColor(shape, XCAFDoc_ColorSurf, col) ||
        colorTool->GetColor(shape, XCAFDoc_ColorGen, col))
    {
        outHex = ColorToHex(col);
        return true;
    }
    return false;
}

std::string DetectStepSchemaHeader(const std::string& stepPath)
{
    std::ifstream f(stepPath, std::ios::binary);
    if (!f.is_open()) return "UNKNOWN";
    std::string buf(8192, '\0');
    f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    buf.resize(static_cast<size_t>(f.gcount()));

    std::string upper = buf;
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

    if (upper.find("AP242") != std::string::npos) return "AP242";
    if (upper.find("AUTOMOTIVE_DESIGN") != std::string::npos || upper.find("AP214") != std::string::npos) return "AP214";
    if (upper.find("CONFIG_CONTROL_DESIGN") != std::string::npos || upper.find("AP203") != std::string::npos) return "AP203";
    return "STEP";
}

double UnitNameToMmScale(const std::string& rawName, std::string& normalizedName)
{
    std::string u = rawName;
    for (char& c : u) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (u.find("MILLI") != std::string::npos || u == "MM") { normalizedName = "MM"; return 1.0; }
    if (u.find("CENTI") != std::string::npos || u == "CM") { normalizedName = "CM"; return 10.0; }
    if (u.find("MICRO") != std::string::npos || u == "UM") { normalizedName = "UM"; return 0.001; }
    if (u.find("INCH") != std::string::npos || u == "IN") { normalizedName = "INCH"; return 25.4; }
    if (u.find("FOOT") != std::string::npos || u == "FT") { normalizedName = "FT"; return 304.8; }
    if (u.find("METRE") != std::string::npos || u.find("METER") != std::string::npos || u == "M") { normalizedName = "M"; return 1000.0; }
    normalizedName = u.empty() ? "MM" : u;
    return 1.0;
}

int RunBrepToStep(const std::string& inBrep, const std::string& outStep, const std::string& schema, const std::string& partsPath)
{
    TopoDS_Shape shape;
    BRep_Builder builder;
    if (!BRepTools::Read(shape, inBrep.c_str(), builder) || shape.IsNull())
    {
        std::cerr << "Failed to read input .brep: " << inBrep << "\n";
        return 2;
    }

    // Heal topology, build missing 2D pcurves/3D curves, and normalize tolerances cleanly
    BRepLib::BuildCurves3d(shape);
    occ::handle<ShapeFix_Shape> fixer = new ShapeFix_Shape(shape);
    fixer->SetPrecision(1e-4);
    fixer->SetMinTolerance(1e-6);
    fixer->SetMaxTolerance(0.05);
    fixer->Perform();
    TopoDS_Shape healed = fixer->Shape();
    if (!healed.IsNull())
    {
        shape = healed;
    }

    // Register STEP parameters before selecting the schema on the writer.
    STEPControl_Controller::Init();
    Interface_Static::SetCVal("write.step.unit", "MM");
    if (!Interface_Static::SetCVal("write.step.schema", schema.c_str()))
    {
        std::cerr << "Unsupported STEP schema: " << schema << "\n";
        return 3;
    }
    json look = json::object();
    if (!partsPath.empty())
    {
        std::ifstream in(partsPath, std::ios::binary);
        look = json::parse(in, nullptr, false);
        if (look.is_discarded()) look = json::object();
    }
    const json parts = look.value("parts", json::array());

    std::vector<TopoDS_Shape> solids;
    if (shape.ShapeType() == TopAbs_COMPOUND)
    {
        for (TopoDS_Iterator it(shape); it.More(); it.Next()) solids.push_back(it.Value());
    }
    else
    {
        solids.push_back(shape);
    }
    if (!parts.empty() && parts.size() != solids.size())
    {
        std::cerr << "Expected " << parts.size() << " parts but the geometry holds " << solids.size() << "\n";
        return 3;
    }

    occ::handle<TDocStd_Document> doc;
    XCAFApp_Application::GetApplication()->NewDocument("MDTV-XCAF", doc);
    XCAFDoc_DocumentTool::SetLengthUnit(doc, 0.001);
    auto shapeTool = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
    auto colorTool = XCAFDoc_DocumentTool::ColorTool(doc->Main());
    const auto setName = [](const TDF_Label& label, const std::string& name) {
        if (!name.empty()) TDataStd_Name::Set(label, TCollection_ExtendedString(name.c_str(), true));
    };
    const TDF_Label assembly = solids.size() > 1 ? shapeTool->NewShape() : TDF_Label();
    if (!assembly.IsNull()) setName(assembly, look.value("name", ""));

    for (size_t i = 0; i < solids.size(); ++i)
    {
        const json part = i < parts.size() ? parts[i] : json::object();
        const TDF_Label label = shapeTool->AddShape(solids[i], false);
        setName(label, part.value("name", ""));
        Quantity_Color color;
        if (HexToColor(part.value("color", ""), color)) colorTool->SetColor(label, color, XCAFDoc_ColorGen);
        for (const auto& mark : part.value("faceColors", json::array()))
        {
            if (!HexToColor(mark.value("color", ""), color)) continue;
            const auto at = mark.value("centroid", std::vector<double>{});
            const double area = mark.value("area", 0.0);
            if (at.size() < 3) continue;
            TopoDS_Shape best;
            double bestDist = std::max(0.05, 0.02 * std::sqrt(area));
            for (TopExp_Explorer ex(solids[i], TopAbs_FACE); ex.More(); ex.Next())
            {
                GProp_GProps props;
                BRepGProp::SurfaceProperties(ex.Current(), props);
                const double dist = props.CentreOfMass().Distance(gp_Pnt(at[0], at[1], at[2]));
                if (dist > bestDist || std::abs(props.Mass() - area) > 0.02 * area + 1e-3) continue;
                bestDist = dist;
                best = ex.Current();
            }
            if (best.IsNull()) continue;
            const TDF_Label faceLabel = shapeTool->AddSubShape(label, best);
            if (!faceLabel.IsNull()) colorTool->SetColor(faceLabel, color, XCAFDoc_ColorSurf);
        }
        if (!assembly.IsNull())
        {
            const TDF_Label placed = shapeTool->AddComponent(assembly, label, TopLoc_Location());
            setName(placed, part.value("name", ""));
        }
    }
    shapeTool->UpdateAssemblies();

    STEPCAFControl_Writer writer;
    writer.SetColorMode(true);
    writer.SetNameMode(true);
    if (!writer.Transfer(doc, STEPControl_AsIs))
    {
        std::cerr << "STEP transfer failed\n";
        return 3;
    }
    const IFSelect_ReturnStatus wrStatus = writer.Write(outStep.c_str());
    if (wrStatus != IFSelect_RetDone)
    {
        std::cerr << "STEP write failed (status=" << static_cast<int>(wrStatus) << ")\n";
        return 4;
    }
    return 0;
}

int RunStepToBrep(const std::string& inStep, const std::string& outBrep)
{
    STEPControl_Controller::Init();
    Interface_Static::SetCVal("xstep.cascade.unit", "MM");
    STEPControl_Reader reader;
    IFSelect_ReturnStatus st = reader.ReadFile(inStep.c_str());
    if (st != IFSelect_RetDone)
    {
        std::cerr << "STEPControl_Reader::ReadFile failed: " << inStep << "\n";
        return 2;
    }
    reader.SetSystemLengthUnit(1.0);
    reader.TransferRoots();
    TopoDS_Shape shape = reader.OneShape();
    if (shape.IsNull())
    {
        std::cerr << "STEP file produced null shape: " << inStep << "\n";
        return 3;
    }
    BRepTools::Clean(shape);
    if (!BRepTools::Write(shape, outBrep.c_str()))
    {
        std::cerr << "BRepTools::Write failed: " << outBrep << "\n";
        return 4;
    }
    return 0;
}

occ::handle<Geom_BSplineSurface> BasisSpline(const TopoDS_Face& face)
{
    TopLoc_Location loc;
    auto surface = BRep_Tool::Surface(face, loc);
    auto trim = occ::handle<Geom_RectangularTrimmedSurface>::DownCast(surface);
    if (!trim.IsNull()) surface = trim->BasisSurface();
    return occ::handle<Geom_BSplineSurface>::DownCast(surface);
}

// A trim can cross the periodic seam. BRepGProp subdivides at the basis
// knots only, missing spans in the next period. SMLib can also split the
// face at that seam and mesh the wrong side. Put a whole period at the
// start of the trim, retaining the same points, pcurves and topology.
TopoDS_Shape AlignPeriodicSplines(const TopoDS_Shape& shape)
{
    BRepBuilderAPI_Copy copy;
    for (TopExp_Explorer fx(shape, TopAbs_FACE); fx.More(); fx.Next())
    {
        const auto& face = TopoDS::Face(fx.Current());
        const auto basis = BasisSpline(face);
        if (basis.IsNull() || (!basis->IsUPeriodic() && !basis->IsVPeriodic())) continue;

        double u0, u1, v0, v1, firstU, lastU, firstV, lastV;
        basis->Bounds(u0, u1, v0, v1);
        BRepTools::UVBounds(face, firstU, lastU, firstV, lastV);
        const double tol = Precision::PConfusion();
        const bool wrapU = basis->IsUPeriodic() && (firstU < u0 - tol || lastU > u1 + tol);
        const bool wrapV = basis->IsVPeriodic() && (firstV < v0 - tol || lastV > v1 + tol);
        if (!wrapU && !wrapV) continue;

        // Faces using the same surface can have different trims. Copy their
        // geometry independently, keeping the shared edges of the solid.
        if (!copy.IsDone()) copy.Perform(shape);
        const auto spline = BasisSpline(TopoDS::Face(copy.ModifiedShape(face)));
        if (wrapU) { u0 = firstU; u1 = u0 + basis->UPeriod(); }
        if (wrapV) { v0 = firstV; v1 = v0 + basis->VPeriod(); }
        spline->CheckAndSegment(u0, u1, v0, v1);

        // Segment can return the equivalent interval one or more periods
        // away. Keep the original parameter values used by the edge curves.
        if (wrapU)
        {
            auto knots = spline->UKnots();
            const double shift = u0 - knots.First();
            for (double& knot : knots) knot += shift;
            spline->SetUKnots(knots);
            spline->SetUPeriodic();
        }
        if (wrapV)
        {
            auto knots = spline->VKnots();
            const double shift = v0 - knots.First();
            for (double& knot : knots) knot += shift;
            spline->SetVKnots(knots);
            spline->SetVPeriodic();
        }
    }
    return copy.IsDone() ? copy.Shape() : shape;
}

int RunInspectStep(const std::string& inStep)
{
    STEPControl_Controller::Init();
    Interface_Static::SetCVal("xstep.cascade.unit", "MM");
    STEPControl_Reader reader;
    IFSelect_ReturnStatus st = reader.ReadFile(inStep.c_str());
    if (st != IFSelect_RetDone)
    {
        std::cout << json{ { "ok", false }, { "error", "STEPControl_Reader failed" } }.dump() << "\n";
        return 2;
    }

    NCollection_Sequence<TCollection_AsciiString> lenUnits, angUnits, solidAngUnits;
    reader.FileUnits(lenUnits, angUnits, solidAngUnits);
    std::string sourceUnits = "MM";
    double unitScale = 1.0;
    if (!lenUnits.IsEmpty())
    {
        unitScale = UnitNameToMmScale(lenUnits.Value(1).ToCString(), sourceUnits);
    }

    reader.SetSystemLengthUnit(1.0);
    reader.TransferRoots();
    TopoDS_Shape shape = reader.OneShape();
    if (shape.IsNull())
    {
        std::cout << json{ { "ok", false }, { "error", "Null shape in STEP" } }.dump() << "\n";
        return 3;
    }

    int solidCount = 0;
    for (TopExp_Explorer ex(shape, TopAbs_SOLID); ex.More(); ex.Next()) ++solidCount;
    int freeShellCount = 0;
    for (TopExp_Explorer ex(shape, TopAbs_SHELL, TopAbs_SOLID); ex.More(); ex.Next()) ++freeShellCount;
    int faceCount = 0;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) ++faceCount;

    GProp_GProps props;
    BRepGProp::VolumeProperties(AlignPeriodicSplines(shape), props, 1e-8);
    const double vol = std::abs(props.Mass());

    Bnd_Box box;
    BRepBndLib::AddOptimal(shape, box, Standard_True, Standard_False);
    double xmin = 0, ymin = 0, zmin = 0, xmax = 0, ymax = 0, zmax = 0;
    if (!box.IsVoid())
    {
        box.Get(xmin, ymin, zmin, xmax, ymax, zmax);
    }

    BRepCheck_Analyzer analyzer(shape);
    const bool valid = analyzer.IsValid() == Standard_True;

    json out = {
        { "ok", true },
        { "valid", valid },
        { "schema", DetectStepSchemaHeader(inStep) },
        { "sourceUnits", sourceUnits },
        { "unitScaleToMm", unitScale },
        { "solids", solidCount },
        { "freeShells", freeShellCount },
        { "faces", faceCount },
        { "volume", vol },
        { "bounds", {
            { "min", { xmin, ymin, zmin } },
            { "max", { xmax, ymax, zmax } }
        }}
    };
    std::cout << out.dump() << "\n";
    return 0;
}

bool IsPurelyNumericOrGeneric(const std::string& s)
{
    if (s.empty()) return true;
    std::string low;
    low.reserve(s.size());
    bool allDigits = true;
    for (char c : s)
    {
        if (!std::isdigit(static_cast<unsigned char>(c))) allDigits = false;
        low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (allDigits) return true;
    if (low == "root" || low == "solid" || low == "compound" || low == "shell" || low == "none" ||
        low == "part" || low == "body" || low == "shape" || low == "assembly" || low == "product" ||
        low == "model" || low == "default" || low == "step" || low == "open cascade step translator")
    {
        return true;
    }
    return false;
}

std::string CleanImportDisplayName(std::string s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    std::string low = s;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* ext : { ".stl", ".step", ".stp", ".obj", ".3mf", ".iges", ".igs" })
    {
        const size_t elen = std::strlen(ext);
        if (low.size() > elen && low.compare(low.size() - elen, elen, ext) == 0)
        {
            s.resize(s.size() - elen);
            break;
        }
    }
    return s;
}

std::string BestComponentName(const std::string& ownName, const std::string& parentPath, const std::string& fallbackStem)
{
    const std::string cleanOwn = CleanImportDisplayName(ownName);
    const std::string cleanStem = CleanImportDisplayName(fallbackStem);
    if (!IsPurelyNumericOrGeneric(cleanOwn)) return cleanOwn;
    if (!parentPath.empty())
    {
        // Walk path segments backwards to find the most specific meaningful component name
        std::string cur = parentPath;
        while (!cur.empty())
        {
            const size_t slash = cur.rfind('/');
            const std::string seg = CleanImportDisplayName((slash == std::string::npos) ? cur : cur.substr(slash + 1));
            if (!IsPurelyNumericOrGeneric(seg))
            {
                if (!cleanOwn.empty() && cleanOwn != seg && std::all_of(cleanOwn.begin(), cleanOwn.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                {
                    return seg + " #" + cleanOwn;
                }
                return seg;
            }
            if (slash == std::string::npos) break;
            cur = cur.substr(0, slash);
        }
    }
    return cleanStem.empty() ? fallbackStem : cleanStem;
}

struct FaceColorMark
{
    std::string colorHex;
    gp_Pnt centroid;
    double area = 0.0;
};

struct ExtractedItem
{
    TopoDS_Shape shape;
    std::string name;
    std::string assemblyPath;
    std::string colorHex;
    // One entry per solid in TopExp order: its own color, and faces that differ from it.
    std::vector<std::string> solidColors;
    std::vector<std::vector<FaceColorMark>> faceColors;
};

// The color closest to the geometry wins: face, then solid, then instance or part, then the parent assembly.
ExtractedItem MakeLeaf(const occ::handle<XCAFDoc_ColorTool>& colorTool, const TopoDS_Shape& shape, const TopLoc_Location& loc,
                       const std::string& name, const std::string& path, std::string color, const std::string& inherited)
{
    if (color.empty()) TryGetShapeColorHex(colorTool, shape, color);
    if (color.empty()) color = inherited;
    ExtractedItem item{ loc.IsIdentity() ? shape : shape.Moved(loc), name, path, color, {}, {} };
    for (TopExp_Explorer sx(shape, TopAbs_SOLID); sx.More(); sx.Next())
    {
        std::string solidColor;
        TryGetShapeColorHex(colorTool, sx.Current(), solidColor);
        std::vector<FaceColorMark> marks;
        std::map<std::string, double> areaByColor;
        for (TopExp_Explorer fx(sx.Current(), TopAbs_FACE); fx.More(); fx.Next())
        {
            FaceColorMark mark;
            TryGetShapeColorHex(colorTool, fx.Current(), mark.colorHex);
            GProp_GProps props;
            BRepGProp::SurfaceProperties(fx.Current(), props, 1e-3);
            mark.area = std::abs(props.Mass());
            mark.centroid = props.CentreOfMass().Transformed(loc.Transformation());
            areaByColor[mark.colorHex] += mark.area;
            marks.push_back(mark);
        }
        if (solidColor.empty()) solidColor = color;
        // Some exporters color only faces. The color covering most of the surface is then the body color.
        if (solidColor.empty() || (areaByColor.size() == 1 && !areaByColor.begin()->first.empty()))
        {
            double best = 0.0;
            for (const auto& [hex, area] : areaByColor)
            {
                if (!hex.empty() && area > best) { best = area; solidColor = hex; }
            }
        }
        marks.erase(std::remove_if(marks.begin(), marks.end(), [&](const FaceColorMark& m) {
            return m.colorHex.empty() || m.colorHex == solidColor;
        }), marks.end());
        item.solidColors.push_back(solidColor);
        item.faceColors.push_back(std::move(marks));
    }
    return item;
}

void CollectXcafLeaves(
    const occ::handle<XCAFDoc_ShapeTool>& shapeTool,
    const occ::handle<XCAFDoc_ColorTool>& colorTool,
    const TDF_Label& label,
    const TopLoc_Location& parentLoc,
    const std::string& parentPath,
    const std::string& inheritedColor,
    std::vector<ExtractedItem>& outItems)
{
    if (label.IsNull()) return;

    std::string myName = LabelName(label);
    std::string myColor;
    TryGetLabelColorHex(colorTool, label, myColor);

    if (shapeTool->IsReference(label))
    {
        TopLoc_Location refLoc = shapeTool->GetLocation(label);
        TopLoc_Location combinedLoc = parentLoc * refLoc;
        TDF_Label referred;
        if (shapeTool->GetReferredShape(label, referred))
        {
            std::string refName = LabelName(referred);
            std::string effectiveName = !myName.empty() ? myName : refName;
            std::string nextPath = parentPath.empty() ? effectiveName : (effectiveName.empty() ? parentPath : (parentPath + "/" + effectiveName));
            std::string refColor = myColor;
            if (refColor.empty()) TryGetLabelColorHex(colorTool, referred, refColor);

            if (shapeTool->IsAssembly(referred))
            {
                NCollection_Sequence<TDF_Label> comps;
                shapeTool->GetComponents(referred, comps);
                for (int i = 1; i <= comps.Length(); ++i)
                {
                    CollectXcafLeaves(shapeTool, colorTool, comps.Value(i), combinedLoc, nextPath,
                                      refColor.empty() ? inheritedColor : refColor, outItems);
                }
            }
            else
            {
                TopoDS_Shape s = shapeTool->GetShape(referred);
                if (!s.IsNull())
                {
                    outItems.push_back(MakeLeaf(colorTool, s, combinedLoc, effectiveName, nextPath, refColor, inheritedColor));
                }
            }
        }
        return;
    }

    std::string nextPath = parentPath.empty() ? myName : (myName.empty() ? parentPath : (parentPath + "/" + myName));

    if (shapeTool->IsAssembly(label))
    {
        TopLoc_Location myLoc = shapeTool->GetLocation(label);
        TopLoc_Location combinedLoc = parentLoc * myLoc;
        NCollection_Sequence<TDF_Label> comps;
        shapeTool->GetComponents(label, comps);
        for (int i = 1; i <= comps.Length(); ++i)
        {
            CollectXcafLeaves(shapeTool, colorTool, comps.Value(i), combinedLoc, nextPath,
                              myColor.empty() ? inheritedColor : myColor, outItems);
        }
        return;
    }

    TopoDS_Shape s = shapeTool->GetShape(label);
    if (!s.IsNull())
    {
        outItems.push_back(MakeLeaf(colorTool, s, parentLoc, myName, nextPath, myColor, inheritedColor));
    }
}

TopoDS_Shape NormalizeSolidForSMLib(const TopoDS_Shape& rawSolid, bool& outWasNegativeScale)
{
    TopoDS_Shape s = rawSolid;
    outWasNegativeScale = false;

    // Bake any TopLoc_Location cleanly into geometry so coordinates are world-space mm
    if (!s.Location().IsIdentity())
    {
        const gp_Trsf trsf = s.Location().Transformation();
        if (trsf.IsNegative())
        {
            outWasNegativeScale = true;
        }
        TopoDS_Shape unlocated = s.Located(TopLoc_Location());
        BRepBuilderAPI_Transform xform(unlocated, trsf, Standard_True);
        if (xform.IsDone() && !xform.Shape().IsNull())
        {
            s = xform.Shape();
        }
    }

    // Eliminate indirect (left-handed) elementary surfaces that break SMLib canonical frames
    try
    {
        TopoDS_Shape direct = ShapeCustom::DirectFaces(s);
        if (!direct.IsNull()) s = direct;
    }
    catch (...) {}

    // Recover analytic elementary surfaces from swept surfaces where exact
    try
    {
        TopoDS_Shape elem = ShapeCustom::SweptToElementary(s);
        if (!elem.IsNull()) s = elem;
    }
    catch (...) {}

    // Lower only remaining general extrusion/revolution/offset surfaces to exact NURBS;
    // keep all analytic Planes, Cylinders, Cones, Spheres, Tori intact!
    try
    {
        TopoDS_Shape lowered = ShapeCustom::ConvertToBSpline(s, true, true, true, false);
        if (!lowered.IsNull()) s = lowered;
    }
    catch (...) {}

    // Fallback: if any face still holds an extrusion, revolution, offset, or other non-BSpline surface
    // that ShapeCustom::ConvertToBSpline could not lower, convert via BRepBuilderAPI_NurbsConvert.
    bool hasUnsupportedSurface = false;
    for (TopExp_Explorer fx(s, TopAbs_FACE); fx.More(); fx.Next())
    {
        BRepAdaptor_Surface surf(TopoDS::Face(fx.Current()), Standard_False);
        const GeomAbs_SurfaceType st = surf.GetType();
        if (st != GeomAbs_Plane && st != GeomAbs_Cylinder && st != GeomAbs_Cone &&
            st != GeomAbs_Sphere && st != GeomAbs_Torus &&
            st != GeomAbs_BezierSurface && st != GeomAbs_BSplineSurface)
        {
            hasUnsupportedSurface = true;
            break;
        }
    }
    // Offset and other non-analytic edge curves have no exact native counterpart either.
    for (TopExp_Explorer ex(s, TopAbs_EDGE); ex.More() && !hasUnsupportedSurface; ex.Next())
    {
        const TopoDS_Edge edge = TopoDS::Edge(ex.Current());
        if (BRep_Tool::Degenerated(edge)) continue;
        const GeomAbs_CurveType ct = BRepAdaptor_Curve(edge).GetType();
        hasUnsupportedSurface = (ct == GeomAbs_OffsetCurve || ct == GeomAbs_OtherCurve);
    }
    if (hasUnsupportedSurface)
    {
        try
        {
            BRepBuilderAPI_NurbsConvert nurbsConv(s, Standard_True);
            if (nurbsConv.IsDone() && !nurbsConv.Shape().IsNull())
            {
                s = nurbsConv.Shape();
            }
        }
        catch (...) {}
    }

    // Ensure 3D curves exist and heal topology/orientation cleanly
    BRepLib::BuildCurves3d(s);
    try
    {
        occ::handle<ShapeFix_Shape> fixer = new ShapeFix_Shape(s);
        fixer->SetPrecision(1e-4);
        fixer->SetMinTolerance(1e-6);
        fixer->SetMaxTolerance(0.05);
        fixer->Perform();
        if (!fixer->Shape().IsNull()) s = fixer->Shape();
    }
    catch (...) {}

    if (s.ShapeType() == TopAbs_SOLID)
    {
        try
        {
            occ::handle<ShapeFix_Solid> sfix = new ShapeFix_Solid(TopoDS::Solid(s));
            sfix->FixShellMode() = 1;
            sfix->FixShellOrientationMode() = 1;
            sfix->Perform();
            if (!sfix->Solid().IsNull()) s = sfix->Solid();
        }
        catch (...) {}
    }

    BRepTools::Clean(s);
    return AlignPeriodicSplines(s);
}

json SurfaceStatsForShape(const TopoDS_Shape& shape)
{
    int planes = 0, cylinders = 0, cones = 0, spheres = 0, tori = 0, bsplines = 0, other = 0;
    for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next())
    {
        BRepAdaptor_Surface surf(TopoDS::Face(ex.Current()), Standard_False);
        switch (surf.GetType())
        {
        case GeomAbs_Plane: ++planes; break;
        case GeomAbs_Cylinder: ++cylinders; break;
        case GeomAbs_Cone: ++cones; break;
        case GeomAbs_Sphere: ++spheres; break;
        case GeomAbs_Torus: ++tori; break;
        case GeomAbs_BezierSurface:
        case GeomAbs_BSplineSurface: ++bsplines; break;
        default: ++other; break;
        }
    }
    return {
        { "planes", planes },
        { "cylinders", cylinders },
        { "cones", cones },
        { "spheres", spheres },
        { "tori", tori },
        { "bsplines", bsplines },
        { "other", other }
    };
}

int RunImportStep(const std::string& inStep, const std::string& outDirStr)
{
    if (!fs::exists(inStep))
    {
        std::cout << json{ { "ok", false }, { "error", "STEP file does not exist: " + inStep } }.dump() << "\n";
        return 2;
    }

    fs::path outDir(outDirStr);
    std::error_code ec;
    fs::create_directories(outDir, ec);
    if (ec)
    {
        std::cout << json{ { "ok", false }, { "error", "Failed to create import directory: " + ec.message() } }.dump() << "\n";
        return 2;
    }

    STEPControl_Controller::Init();
    Interface_Static::SetCVal("xstep.cascade.unit", "MM");

    const std::string schema = DetectStepSchemaHeader(inStep);
    std::string sourceUnits = "MM";
    double unitScaleToMm = 1.0;
    std::vector<std::string> warnings;
    std::vector<ExtractedItem> leaves;

    // 1. Try XCAF reader first (preserves assembly hierarchy, names, colors, units)
    bool xcafOk = false;
    try
    {
        occ::handle<TDocStd_Document> doc;
        occ::handle<XCAFApp_Application> app = XCAFApp_Application::GetApplication();
        app->NewDocument("MDTV-XCAF", doc);

        STEPCAFControl_Reader cafReader;
        cafReader.SetColorMode(true);
        cafReader.SetNameMode(true);
        cafReader.SetLayerMode(true);
        cafReader.SetPropsMode(false);

        IFSelect_ReturnStatus rdSt = cafReader.ReadFile(inStep.c_str());
        if (rdSt == IFSelect_RetDone)
        {
            NCollection_Sequence<TCollection_AsciiString> lenUnits, angUnits, solidAngUnits;
            cafReader.ChangeReader().FileUnits(lenUnits, angUnits, solidAngUnits);
            if (!lenUnits.IsEmpty())
            {
                unitScaleToMm = UnitNameToMmScale(lenUnits.Value(1).ToCString(), sourceUnits);
            }
            cafReader.ChangeReader().SetSystemLengthUnit(1.0);

            if (cafReader.Transfer(doc))
            {
                // Also inspect XCAFDoc_LengthUnit if FileUnits was empty
                occ::handle<XCAFDoc_LengthUnit> lenAttr;
                if (lenUnits.IsEmpty() && doc->Main().FindAttribute(XCAFDoc_LengthUnit::GetID(), lenAttr) && !lenAttr.IsNull())
                {
                    unitScaleToMm = UnitNameToMmScale(lenAttr->GetUnitName().ToCString(), sourceUnits);
                }

                occ::handle<XCAFDoc_ShapeTool> shapeTool = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
                occ::handle<XCAFDoc_ColorTool> colorTool = XCAFDoc_DocumentTool::ColorTool(doc->Main());
                NCollection_Sequence<TDF_Label> freeLabels;
                shapeTool->GetFreeShapes(freeLabels);

                for (int i = 1; i <= freeLabels.Length(); ++i)
                {
                    CollectXcafLeaves(shapeTool, colorTool, freeLabels.Value(i), TopLoc_Location(), "", "", leaves);
                }
                xcafOk = !leaves.empty();
            }
        }
    }
    catch (const std::exception& e)
    {
        warnings.push_back(std::string("XCAF metadata reader fallback: ") + e.what());
    }
    catch (...)
    {
        warnings.push_back("XCAF metadata reader fell back to direct STEP reader.");
    }

    // 2. Fallback to basic STEPControl_Reader if XCAF yielded no leaves
    if (!xcafOk)
    {
        STEPControl_Reader reader;
        IFSelect_ReturnStatus rdSt = reader.ReadFile(inStep.c_str());
        if (rdSt != IFSelect_RetDone)
        {
            std::cout << json{ { "ok", false }, { "error", "This file is damaged or is not a STEP file." } }.dump() << "\n";
            return 2;
        }
        NCollection_Sequence<TCollection_AsciiString> lenUnits, angUnits, solidAngUnits;
        reader.FileUnits(lenUnits, angUnits, solidAngUnits);
        if (!lenUnits.IsEmpty())
        {
            unitScaleToMm = UnitNameToMmScale(lenUnits.Value(1).ToCString(), sourceUnits);
        }
        reader.SetSystemLengthUnit(1.0);
        reader.TransferRoots();
        TopoDS_Shape one = reader.OneShape();
        if (one.IsNull())
        {
            std::cout << json{ { "ok", false }, { "error", "STEP file contained no transferable geometry." } }.dump() << "\n";
            return 3;
        }
        leaves.push_back({ one, fs::path(inStep).stem().string(), "", "", {}, {} });
    }

    // 3. Extract solids, try to promote closed shells, and accurately count any unsupported entities
    json solidsJson = json::array();
    int solidIndex = 0;
    int skippedOpenShells = 0;
    int skippedFreeFaces = 0;
    int skippedWireEdges = 0;

    const std::string fallbackStem = fs::path(inStep).stem().string();

    int expectedSolids = 0;
    int processedSolids = 0;
    int freeShellCount = 0;
    for (const auto& leaf : leaves)
    {
        for (TopExp_Explorer ex(leaf.shape, TopAbs_SOLID); ex.More(); ex.Next()) ++expectedSolids;
        for (TopExp_Explorer ex(leaf.shape, TopAbs_SHELL, TopAbs_SOLID); ex.More(); ex.Next()) ++freeShellCount;
    }

    auto emitSolid = [&](const TopoDS_Shape& rawSolid, const std::string& baseName, const std::string& asmPath, const std::string& colorHex, const std::vector<FaceColorMark>& faceColors, int subIdx, int totalInLeaf, bool healedFromShell) {
        std::cout << "@solid " << processedSolids++ << " " << expectedSolids << " " << BestComponentName(baseName, asmPath, fallbackStem) << std::endl;
        bool wasNeg = false;
        TopoDS_Shape cleanSolid = NormalizeSolidForSMLib(rawSolid, wasNeg);

        json faceAreas = json::array();
        for (TopExp_Explorer fx(cleanSolid, TopAbs_FACE); fx.More(); fx.Next())
        {
            GProp_GProps faceProps;
            BRepGProp::SurfaceProperties(fx.Current(), faceProps, 1e-6);
            faceAreas.push_back(std::abs(faceProps.Mass()));
        }
        GProp_GProps props;
        BRepGProp::VolumeProperties(cleanSolid, props, 1e-7);
        const double signedVolume = props.Mass();
        if (signedVolume < -1e-9) cleanSolid.Reverse();
        const double vol = std::abs(signedVolume);
        const int faceCount = static_cast<int>(faceAreas.size());
        int edgeCount = 0;
        for (TopExp_Explorer ex(cleanSolid, TopAbs_EDGE); ex.More(); ex.Next()) ++edgeCount;

        if (faceCount < 2)
        {
            warnings.push_back("Skipped degenerate solid with fewer than 2 faces (" + baseName + ").");
            return;
        }

        Bnd_Box box;
        BRepBndLib::AddOptimal(cleanSolid, box, Standard_True, Standard_False);
        double xmin = 0, ymin = 0, zmin = 0, xmax = 0, ymax = 0, zmax = 0;
        if (!box.IsVoid()) box.Get(xmin, ymin, zmin, xmax, ymax, zmax);

        BRepCheck_Analyzer analyzer(cleanSolid);
        const bool valid = analyzer.IsValid() == Standard_True;

        std::string solidName = BestComponentName(baseName, asmPath, fallbackStem);
        if (totalInLeaf > 1)
        {
            solidName += " " + std::to_string(subIdx + 1);
        }

        const std::string brepFile = "solid_" + std::to_string(solidIndex) + ".brep";
        const fs::path brepPath = outDir / brepFile;
        if (!BRepTools::Write(cleanSolid, brepPath.string().c_str()))
        {
            warnings.push_back("Failed to serialize intermediate .brep for " + solidName);
            return;
        }

        json faceColorJson = json::array();
        for (const auto& m : faceColors)
        {
            faceColorJson.push_back({ { "color", m.colorHex }, { "area", m.area },
                                      { "centroid", { m.centroid.X(), m.centroid.Y(), m.centroid.Z() } } });
        }

        solidsJson.push_back({
            { "index", solidIndex },
            { "name", solidName },
            { "assemblyPath", asmPath },
            { "colorHex", colorHex },
            { "brepFile", brepFile },
            { "valid", valid },
            { "healedFromShell", healedFromShell },
            { "mirroredTransform", wasNeg },
            { "volume", vol },
            { "faceCount", faceCount },
            { "edgeCount", edgeCount },
            { "faceAreas", faceAreas },
            { "faceColors", faceColorJson },
            { "surfaceStats", SurfaceStatsForShape(cleanSolid) },
            { "bounds", {
                { "min", { xmin, ymin, zmin } },
                { "max", { xmax, ymax, zmax } }
            }}
        });
        ++solidIndex;
    };

    for (const auto& leaf : leaves)
    {
        // 3a. Extract all genuine solids
        std::vector<TopoDS_Shape> leafSolids;
        for (TopExp_Explorer ex(leaf.shape, TopAbs_SOLID); ex.More(); ex.Next())
        {
            leafSolids.push_back(ex.Current());
        }
        for (size_t k = 0; k < leafSolids.size(); ++k)
        {
            emitSolid(leafSolids[k], leaf.name, leaf.assemblyPath,
                      k < leaf.solidColors.size() ? leaf.solidColors[k] : leaf.colorHex,
                      k < leaf.faceColors.size() ? leaf.faceColors[k] : std::vector<FaceColorMark>{}, static_cast<int>(k), static_cast<int>(leafSolids.size()), false);
        }

        // 3b. Inspect free shells (not owned by any solid): promote if watertight closed, otherwise report honestly
        std::vector<TopoDS_Shape> freeShells;
        for (TopExp_Explorer ex(leaf.shape, TopAbs_SHELL, TopAbs_SOLID); ex.More(); ex.Next())
        {
            freeShells.push_back(ex.Current());
        }
        if (!freeShells.empty())
        {
            // Try sewing free shells in this leaf in case a solid was exported as separate face shells
            BRepBuilderAPI_Sewing sewer(1e-3);
            for (const auto& sh : freeShells) sewer.Add(sh);
            sewer.Perform();
            TopoDS_Shape sewn = sewer.SewedShape();
            std::vector<TopoDS_Shape> promotedSolids;
            for (TopExp_Explorer ex(sewn, TopAbs_SHELL); ex.More(); ex.Next())
            {
                TopoDS_Shell sh = TopoDS::Shell(ex.Current());
                occ::handle<ShapeFix_Shell> shFix = new ShapeFix_Shell(sh);
                shFix->Perform();
                sh = shFix->Shell();
                if (BRep_Tool::IsClosed(sh))
                {
                    BRepBuilderAPI_MakeSolid ms(sh);
                    if (ms.IsDone() && !ms.Solid().IsNull())
                    {
                        GProp_GProps vp;
                        BRepGProp::VolumeProperties(AlignPeriodicSplines(ms.Solid()), vp, 1e-6);
                        if (std::abs(vp.Mass()) > 1e-4)
                        {
                            promotedSolids.push_back(ms.Solid());
                            continue;
                        }
                    }
                }
                ++skippedOpenShells;
            }
            for (size_t pk = 0; pk < promotedSolids.size(); ++pk)
            {
                emitSolid(promotedSolids[pk], leaf.name, leaf.assemblyPath, leaf.colorHex, {}, static_cast<int>(pk), static_cast<int>(promotedSolids.size()), true);
            }
            if (!promotedSolids.empty())
            {
                warnings.push_back("Promoted " + std::to_string(promotedSolids.size()) + " closed surface shell(s) to solid(s).");
            }
        }

        // 3c. Count unsupported free faces (not inside any shell) and wireframe edges (not inside any face)
        for (TopExp_Explorer ex(leaf.shape, TopAbs_FACE, TopAbs_SHELL); ex.More(); ex.Next())
        {
            ++skippedFreeFaces;
        }
        for (TopExp_Explorer ex(leaf.shape, TopAbs_EDGE, TopAbs_FACE); ex.More(); ex.Next())
        {
            ++skippedWireEdges;
        }
    }

    if (skippedOpenShells > 0)
    {
        warnings.push_back("Skipped " + std::to_string(skippedOpenShells) + " open surface shell(s) that do not form closed solids.");
    }
    if (skippedFreeFaces > 0)
    {
        warnings.push_back("Skipped " + std::to_string(skippedFreeFaces) + " free surface face(s) not part of a solid.");
    }
    if (skippedWireEdges > 0)
    {
        warnings.push_back("Skipped " + std::to_string(skippedWireEdges) + " wireframe/curve edge(s) not part of a solid.");
    }

    json manifest = {
        { "ok", solidIndex > 0 },
        { "error", solidIndex > 0 ? "" : "It holds only open surfaces or lines." },
        { "schema", schema },
        { "sourceUnits", sourceUnits },
        { "unitScaleToMm", unitScaleToMm },
        { "totalSolids", solidIndex },
        { "freeShells", freeShellCount },
        { "skippedOpenShells", skippedOpenShells },
        { "skippedFreeFaces", skippedFreeFaces },
        { "skippedWireEdges", skippedWireEdges },
        { "warnings", warnings },
        { "solids", solidsJson }
    };

    std::ofstream mf(outDir / "manifest.json");
    if (mf.is_open())
    {
        mf << manifest.dump(2) << "\n";
    }

    std::cout << manifest.dump() << "\n";
    return solidIndex > 0 ? 0 : 5;
}

// The surface of a binary or text STL in its own units, 0 when it cannot be read.
double StlArea(const char* path)
{
    std::ifstream in(path, std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    double area = 0;
    auto add = [&area](const float* v)
    {
        const gp_Vec a(v[3] - v[0], v[4] - v[1], v[5] - v[2]), b(v[6] - v[0], v[7] - v[1], v[8] - v[2]);
        area += a.Crossed(b).Magnitude() / 2;
    };
    std::uint32_t count = 0;
    if (data.size() >= 84) std::memcpy(&count, data.data() + 80, 4);
    float v[9];
    if (count && data.size() == 84 + std::uint64_t(count) * 50)
    {
        for (std::uint32_t i = 0; i < count; ++i)
        {
            std::memcpy(v, data.data() + 84 + std::size_t(i) * 50 + 12, sizeof v);
            add(v);
        }
        return area;
    }
    std::istringstream text(data);
    std::string word;
    int n = 0;
    while (text >> word)
        if (word == "vertex" && text >> v[n] >> v[n + 1] >> v[n + 2] && (n += 3) == 9)
        {
            add(v);
            n = 0;
        }
    return area;
}

// Produces only a candidate. A caller must import it normally and check it
// against the source mesh before offering it as an editable part.
int MeshToStep(const char* input, const char* output, const std::string& units, bool keepStrips)
{
    stl2step::Options options;
    options.input = input;
    options.output = output;
    options.smooth = true;
    // This takes a single flat strip between two faces for a rounding, so it
    // turns chamfers round. Real roundings are found without it.
    options.smoothFillets = false;
    options.keepStrips = keepStrips;
    options.threads = 1;
    if (units == "cm") options.scale = 10;
    else if (units == "in") options.scale = 25.4;
    else if (units != "mm") return 1;

    std::error_code ec;
    if (options.output.empty() || fs::exists(output, ec) || ec)
    {
        std::cerr << "Choose a new STEP file.\n";
        return 1;
    }
    auto result = stl2step::convert(options);
    // A broad plane can take in the start of a shallow curve. If the analytic
    // rebuild then reverts to more facets than the editor can use, try a
    // tighter plane fit once. Both attempts share the caller's deadline.
    if (!keepStrips && result.ok && result.watertight && result.smoothRevertedComponents > 0 &&
        result.facesAfterSmooth > 200 && result.facesAfterSmooth > result.triangles / 2)
    {
        if (!fs::remove(output, ec) || ec) return 1;
        options.smoothTolMM = 0.005;
        result = stl2step::convert(options);
    }
    // Warnings are no reason to refuse: they say what stayed faceted.
    if (!result.ok || !result.watertight ||
        result.openShells || !result.solids || result.components != result.solids)
    {
        fs::remove(output, ec);
        std::cerr << json({{"error", result.error.empty() ? "Could not make a closed solid." : result.error},
                           {"warnings", result.warnings}}).dump() << "\n";
        return 5;
    }
    // Its own checks look at corners, so a flat that became round can slip through.
    // The two volumes tell: spread over the surface, the difference stays tiny.
    const double area = StlArea(input) * options.scale * options.scale;
    if (!(result.stepVolumeMM3 > 0) || !(area > 0) ||
        std::abs(result.stepVolumeMM3 - result.meshVolumeMM3) > 0.05 * area)
    {
        fs::remove(output, ec);
        std::cerr << json({{"error", "The result does not have the volume of the mesh."}}).dump() << "\n";
        return 5;
    }
    std::cout << "{\"candidate\":true}\n";
    return 0;
}

} // namespace

// Opt out of Windows background throttling, because someone is waiting on this import.
static void RequestForegroundScheduling()
{
#if defined(_WIN32) && defined(PROCESS_POWER_THROTTLING_EXECUTION_SPEED)
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    state.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state));
#endif
}

int main(int argc, char** argv)
{
    RequestForegroundScheduling();
    if (argc < 3)
    {
        std::cerr << "Usage:\n"
                  << "  step_bridge mesh-to-step <in.stl> <new.step> [mm|cm|in] [--keep-strips]\n"
                  << "  step_bridge brep-to-step <in.brep> <out.step> [--schema AP242DIS|AP214IS] [--parts parts.json]\n"
                  << "  step_bridge step-to-brep <in.step> <out.brep>\n"
                  << "  step_bridge inspect-step <in.step>\n"
                  << "  step_bridge import-step <in.step> <out_dir>\n";
        return 1;
    }

    const std::string cmd = argv[1];
    if (cmd == "mesh-to-step")
    {
        if (argc < 4 || argc > 6 || (argc == 6 && std::string(argv[5]) != "--keep-strips")) return 1;
        return MeshToStep(argv[2], argv[3], argc >= 5 ? argv[4] : "mm", argc == 6);
    }
    if (cmd == "brep-to-step")
    {
        if (argc < 4) return 1;
        std::string schema = "AP242DIS";
        std::string partsPath;
        for (int i = 4; i + 1 < argc; i += 2)
        {
            std::string flag = argv[i];
            if (flag == "--schema") schema = argv[i + 1];
            else if (flag == "--parts") partsPath = argv[i + 1];
        }
        return RunBrepToStep(argv[2], argv[3], schema, partsPath);
    }
    if (cmd == "step-to-brep")
    {
        if (argc < 4) return 1;
        return RunStepToBrep(argv[2], argv[3]);
    }
    if (cmd == "inspect-step")
    {
        return RunInspectStep(argv[2]);
    }
    if (cmd == "import-step")
    {
        if (argc < 4) return 1;
        return RunImportStep(argv[2], argv[3]);
    }

    std::cerr << "Unknown command: " << cmd << "\n";
    return 1;
}
