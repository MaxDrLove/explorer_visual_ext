#include "graphics.h"
#include <miniz.h>
#include <charconv>
#include <cmath>

namespace eve {
namespace {
struct Point {
    float x, y, z;
    Point operator-(Point p) const { return {x-p.x, y-p.y, z-p.z}; }
};
using Face = std::array<UINT, 3>;
struct Mesh {
    std::vector<Point> points;
    std::vector<Face> faces;
    Point lo{1e15f, 1e15f, 1e15f}, hi{-1e15f, -1e15f, -1e15f};
    void vertex(Point p) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, points.size() >= 300000 ||
            !(std::abs(p.x) < 1e12f && std::abs(p.y) < 1e12f && std::abs(p.z) < 1e12f));
        points.push_back(p);
        lo = {std::min(lo.x,p.x), std::min(lo.y,p.y), std::min(lo.z,p.z)};
        hi = {std::max(hi.x,p.x), std::max(hi.y,p.y), std::max(hi.z,p.z)};
    }
    void face(UINT a, UINT b, UINT c) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, faces.size() >= 100000 ||
            std::max({a,b,c}) >= points.size());
        faces.push_back({a,b,c});
    }
};
using Text = std::string_view;
Text token(Text& line) {
    const auto at = line.find_first_not_of(" \t\r\n");
    if (at == Text::npos || line[at] == '#') { line = {}; return {}; }
    line.remove_prefix(at);
    const auto word = line.substr(0, line.find_first_of(" \t\r\n#"));
    line.remove_prefix(word.size());
    return word;
}
template<typename T> T parse(Text s) {
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, s.empty());
    if (s.front() == '+') s.remove_prefix(1);
    T value{};
    auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), value);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, ec != std::errc{} || end != s.data() + s.size());
    return value;
}
Point point(Text& line) {
    return {parse<float>(token(line)), parse<float>(token(line)), parse<float>(token(line))};
}
bool binaryStl(Bytes b) {
    return b.size() >= 84 && 84 + 50ull * number(b, 80, 4, true) == b.size();
}
void stl(Bytes b, Mesh& mesh) {
    if (binaryStl(b)) {
        for (size_t i = 84; i < b.size(); i += 50) {
            const auto a = static_cast<UINT>(mesh.points.size());
            for (size_t j = i + 12; j < i + 48; j += 12) {
                Point p{};
                static_assert(sizeof(p) == 12);
                memcpy(&p, b.data() + j, 12);
                mesh.vertex(p);
            }
            mesh.face(a, a+1, a+2);
        }
    } else {
        auto text = chars(b);
        while (!text.empty()) {
            auto line = text.substr(0, text.find('\n'));
            text.remove_prefix(std::min(text.size(), line.size() + 1));
            if (token(line) == "vertex") {
                mesh.vertex(point(line));
                const auto n = static_cast<UINT>(mesh.points.size());
                if (n % 3 == 0) mesh.face(n-3, n-2, n-1);
            }
        }
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, mesh.points.size() % 3 != 0);
    }
}
void polygon(Text line, Mesh& mesh, bool obj) {
    const auto count = obj ? 0u : parse<UINT>(token(line));
    UINT first{}, prev{}, n{};
    while (obj || n < count) {
        auto t = token(line);
        if (t.empty()) break;
        int64_t index = parse<int>(t.substr(0, t.find('/')));
        if (obj) index = index < 0 ? static_cast<int64_t>(mesh.points.size()) + index : index - 1;
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, index < 0 || index >= static_cast<int64_t>(mesh.points.size()));
        const auto v = static_cast<UINT>(index);
        if (!n) first = v;
        if (n >= 2) mesh.face(first, prev, v);
        prev = v;
        ++n;
    }
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, n < 3 || (!obj && count != n));
}
void polygons(Text text, Text ext, Mesh& mesh) {
    auto next = [&]() {
        while (!text.empty()) {
            auto line = text.substr(0, text.find('\n'));
            text.remove_prefix(std::min(text.size(), line.size() + 1));
            auto rest = line;
            if (!token(rest).empty()) return line;
        }
        return Text{};
    };
    if (ext == ".obj") {
        while (!text.empty()) {
            auto line = next();
            const auto key = token(line);
            if (key == "v") mesh.vertex(point(line));
            if (key == "f") polygon(line, mesh, true);
        }
        return;
    }
    UINT vertices{}, faces{};
    auto first = next();
    if (ext == ".off") {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, token(first) != "OFF");
        auto v = token(first);
        if (v.empty()) { first = next(); v = token(first); }
        vertices = parse<UINT>(v);
        faces = parse<UINT>(token(first));
    } else {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, token(first) != "ply");
        bool ascii = false;
        for (;;) {
            auto line = next();
            auto key = token(line);
            THROW_HR_IF(WINCODEC_ERR_BADIMAGE, key.empty());
            if (key == "end_header") break;
            if (key == "format") ascii = token(line) == "ascii";
            if (key == "element") {
                const auto kind = token(line);
                const auto n = parse<UINT>(token(line));
                if (kind == "vertex") vertices = n;
                else if (kind == "face") faces = n;
                else THROW_HR_IF(WINCODEC_ERR_BADIMAGE, n != 0);
            }
        }
        THROW_HR_IF(WINCODEC_ERR_UNSUPPORTEDOPERATION, !ascii);
    }
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, vertices > 300000 || faces > 100000);
    for (UINT i = 0; i < vertices; ++i) { auto line = next(); mesh.vertex(point(line)); }
    for (UINT i = 0; i < faces; ++i) polygon(next(), mesh, false);
}
template<class T> T attribute(IXmlReader* xml, const wchar_t* key) {
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, xml->MoveToAttributeByName(key, nullptr) != S_OK);
    const wchar_t* value{};
    UINT length{};
    THROW_IF_FAILED(xml->GetValue(&value, &length));
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, length > 48);
    char digits[48];
    for (UINT i = 0; i < length; ++i) {
        THROW_HR_IF(WINCODEC_ERR_BADIMAGE, value[i] > 127);
        digits[i] = static_cast<char>(value[i]);
    }
    THROW_IF_FAILED(xml->MoveToElement());
    return parse<T>(Text(digits, length));
}
void threeMF(Bytes data, Mesh& mesh) {
    mz_zip_archive zip{};
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, !mz_zip_reader_init_mem(&zip, data.data(), data.size(), 0));
    auto close = wil::scope_exit([&] { mz_zip_reader_end(&zip); });
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, mz_zip_reader_get_num_files(&zip) > 4096);
    const int entry = mz_zip_reader_locate_file(&zip, "3D/3dmodel.model", nullptr, 0);
    mz_zip_archive_file_stat stat{};
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, entry < 0 || !mz_zip_reader_file_stat(&zip, entry, &stat) ||
        !stat.m_uncomp_size || stat.m_uncomp_size > 16 * MiB || stat.m_is_encrypted);
    Buffer model(stat.m_uncomp_size);
    THROW_HR_IF(WINCODEC_ERR_BADIMAGE, !mz_zip_reader_extract_to_mem(&zip, entry, model.data(), model.size(), 0));
    auto xml = xmlReader(model);
    XmlNodeType type{};
    HRESULT hr{};
    UINT base{};
    while ((hr = xml->Read(&type)) == S_OK) {
        if (type != XmlNodeType_Element) continue;
        const wchar_t* name{};
        THROW_IF_FAILED(xml->GetLocalName(&name, nullptr));
        const std::wstring_view tag(name);
        if (tag == L"mesh") base = static_cast<UINT>(mesh.points.size());
        if (tag == L"vertex") mesh.vertex({attribute<float>(xml.get(), L"x"),
            attribute<float>(xml.get(), L"y"), attribute<float>(xml.get(), L"z")});
        if (tag == L"triangle") {
            auto index = [&](const wchar_t* key) {
                const auto v = attribute<UINT>(xml.get(), key);
                THROW_HR_IF(WINCODEC_ERR_BADIMAGE, v >= mesh.points.size() - base);
                return v + base;
            };
            mesh.face(index(L"v1"), index(L"v2"), index(L"v3"));
        }
    }
    THROW_IF_FAILED(hr);
}
Result<Mesh> readMesh(const Document& doc) try {
    Mesh mesh;
    if (doc.extension == ".stl") stl(doc.data, mesh);
    else if (doc.extension == ".3mf") threeMF(doc.data, mesh);
    else polygons(chars(doc.data), doc.extension, mesh);
    if (mesh.faces.empty()) return fail("No triangles in model");
    return mesh;
} catch (const wil::ResultException& e) {
    return fail("Invalid, oversized or unsupported mesh", e.GetErrorCode());
}
Result<Bitmap> render(Mesh& mesh, UINT side) {
    Canvas canvas(side);
    const float edge = static_cast<float>(side);
    const auto center = Point{(mesh.lo.x+mesh.hi.x)/2, (mesh.lo.y+mesh.hi.y)/2, (mesh.lo.z+mesh.hi.z)/2};
    float radius = 0;
    for (auto& p : mesh.points) {
        const auto [x,y,z] = p - center;
        p = {(x-y)*0.707107f, (x+y-2*z)*0.408248f, (x+y+z)*0.577350f};
        radius = std::max({radius, std::abs(p.x), std::abs(p.y)});
    }
    if (radius < 1e-15f) return fail("Degenerate mesh");
    for (auto& p : mesh.points) {
        p.x = edge * (.5f + .44f * p.x / radius);
        p.y = edge * (.5f + .44f * p.y / radius);
        p.z = edge * .44f * p.z / radius;
    }
    const auto& v = mesh.points;
    std::ranges::sort(mesh.faces, {}, [&](const Face& f) { return v[f[0]].z + v[f[1]].z + v[f[2]].z; });
    auto normal = [&](const Face& f) {
        auto u = v[f[1]] - v[f[0]], w = v[f[2]] - v[f[0]];
        return Point{u.y*w.z-u.z*w.y, u.z*w.x-u.x*w.z, u.x*w.y-u.y*w.x};
    };
    const float sign = std::ranges::any_of(mesh.faces, [&](auto f) { return normal(f).z > 0; }) ? 1.f : -1.f;
    // Limit overdraw from overlapping, full-frame triangles in untrusted meshes.
    double budget = 16 * MiB + 64.0 * side * side;
    for (auto f : mesh.faces) {
        const auto n = normal(f);
        if (n.z * sign <= 0) continue;
        budget -= std::abs(n.z) * .5;
        if (budget < 0) return fail("Mesh overdraw limit exceeded");
        const float light = .28f + .72f * std::max(0.f, sign * (-.4f*n.x-.6f*n.y+.69f*n.z) /
            std::hypot(n.x, n.y, n.z));
        canvas.brush->SetColor(D2D1::ColorF(.25f*light, .71f*light, .98f*light));
        wil::com_ptr<ID2D1PathGeometry> path;
        wil::com_ptr<ID2D1GeometrySink> sink;
        THROW_IF_FAILED(canvas.factory->CreatePathGeometry(path.put()));
        THROW_IF_FAILED(path->Open(sink.put()));
        sink->BeginFigure({v[f[0]].x, v[f[0]].y}, D2D1_FIGURE_BEGIN_FILLED);
        for (auto i : {f[1], f[2]}) sink->AddLine({v[i].x, v[i].y});
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        THROW_IF_FAILED(sink->Close());
        canvas.target->FillGeometry(path.get(), canvas.brush.get());
    }
    return canvas.finish();
}
class Model3DHandler final : public IFormatHandler {
    std::string_view name() const noexcept override { return "Model3DHandler"; }
    std::span<const Text> extensions() const noexcept override {
        static constexpr Text list[]{".stl",".obj",".ply",".off",".3mf"};
        return list;
    }
    bool probe(Text ext, Bytes data) const override {
        auto text = chars(data);
        if (ext == ".3mf") return text.starts_with("PK\x03\x04");
        if (ext == ".stl") return binaryStl(data) || token(text) == "solid";
        if (ext == ".off") return token(text) == "OFF";
        if (ext == ".ply") return token(text) == "ply";
        return !text.contains('\0') && (text.contains("v ") || text.contains("v\t"));
    }
    Result<Bitmap> render_thumbnail(const Document& doc, UINT side) const override {
        auto mesh = readMesh(doc);
        if (!mesh) return std::unexpected(mesh.error());
        return render(*mesh, side);
    }
    Result<Properties> read_properties(const Document& doc) const override {
        auto m = readMesh(doc);
        if (!m) return std::unexpected(m.error());
        const auto a = m->lo, b = m->hi;
        return Properties{.comment = std::format(L"{} {} | {} {} | {} ({}, {}, {}) - ({}, {}, {})",
            m->points.size(), doc.language.text(L"vertices"), m->faces.size(),
            m->faces.size() == 1 ? L"triangle" : L"triangles", doc.language.text(L"bbox"),
            a.x, a.y, a.z, b.x, b.y, b.z),
            .vertices = m->points.size(), .triangles = m->faces.size()};
    }
};
}
const IFormatHandler& model3D() { static Model3DHandler h; return h; }
}
