#include "office_model.h"
#include "tools.h"

namespace eve::office {
namespace {
std::string text(const doc::Node* parent, std::string_view name) {
    const doc::Node* node = parent ? parent->child(name) : nullptr;
    return node ? node->content() : std::string();
}
}

Result<bool> isWord(const doc::Package& package) {
    if (package.find("word/document.xml")) return true;
    if (package.find("ppt/presentation.xml")) return false;
    return fail("Not a Word or PowerPoint document", WINCODEC_ERR_BADIMAGE);
}

Meta readMeta(const doc::Package& package) {
    Meta meta;
    if (const auto core = doc::readXml(package, "docProps/core.xml", 1 * MiB)) {
        const doc::Node* root = core->find("coreProperties");
        if (!root) root = &*core;
        meta.title = text(root, "title");
        meta.author = text(root, "creator");
        meta.modifiedBy = text(root, "lastModifiedBy");
        meta.subject = text(root, "subject");
        meta.keywords = text(root, "keywords");
        meta.description = text(root, "description");
        meta.created = text(root, "created");
        meta.modified = text(root, "modified");
    }
    if (const auto app = doc::readXml(package, "docProps/app.xml", 1 * MiB)) {
        const doc::Node* root = app->find("Properties");
        if (!root) root = &*app;
        meta.application = text(root, "Application");
        meta.company = text(root, "Company");
        meta.pages = text(root, "Pages");
        meta.words = text(root, "Words");
        meta.characters = text(root, "Characters");
        meta.slides = text(root, "Slides");
    }
    return meta;
}

wil::com_ptr<IWICBitmapSource> readThumbnail(const doc::Package& package) {
    const std::vector<std::string> names{"docProps/thumbnail.jpeg", "docProps/thumbnail.jpg", "docProps/thumbnail.png"};
    return doc::firstPicture(package, names, 2);
}

std::wstring pictureUri(std::string_view name, Bytes bytes) {
    const auto dot = name.rfind('.');
    const auto extension = dot == name.npos ? std::string() : doc::lower(name.substr(dot));
    std::wstring_view mime;
    if (extension == ".png") mime = L"image/png";
    else if (extension == ".jpg" || extension == ".jpeg" || extension == ".jpe" || extension == ".jfif") mime = L"image/jpeg";
    else if (extension == ".gif") mime = L"image/gif";
    else if (extension == ".bmp") mime = L"image/bmp";
    else if (extension == ".tif" || extension == ".tiff") mime = L"image/tiff";
    else if (extension == ".webp") mime = L"image/webp";
    else return {};
    static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::wstring uri = L"data:";
    uri += mime;
    uri += L";base64,";
    uri.reserve(uri.size() + (bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const uint32_t a = octet(bytes, i), b = i + 1 < bytes.size() ? octet(bytes, i + 1) : 0,
                       c = i + 2 < bytes.size() ? octet(bytes, i + 2) : 0;
        const uint32_t n = (a << 16) | (b << 8) | c;
        uri += static_cast<wchar_t>(alphabet[(n >> 18) & 63]);
        uri += static_cast<wchar_t>(alphabet[(n >> 12) & 63]);
        uri += i + 1 < bytes.size() ? static_cast<wchar_t>(alphabet[(n >> 6) & 63]) : L'=';
        uri += i + 2 < bytes.size() ? static_cast<wchar_t>(alphabet[n & 63]) : L'=';
    }
    return uri;
}

Relations relationsOf(const doc::Package& package, std::string_view part) {
    Relations relations;
    const auto slash = part.rfind('/');
    const std::string folder(slash == part.npos ? std::string_view() : part.substr(0, slash + 1));
    const std::string file(slash == part.npos ? part : part.substr(slash + 1));
    const auto xml = doc::readXml(package, folder + "_rels/" + file + ".rels", 2 * MiB);
    if (!xml) return relations;
    for (const doc::Node* node : xml->all("Relationship", 8192)) {
        const std::string id(node->attr("Id"));
        if (id.empty()) continue;
        const auto kind = node->attr("Type");
        const auto cut = kind.rfind('/');
        relations.emplace(id, Relation{std::string(node->attr("Target")), doc::iequals(node->attr("TargetMode"), "External"),
                                       std::string(cut == kind.npos ? kind : kind.substr(cut + 1))});
    }
    return relations;
}

std::string_view lastAttr(const doc::Node& node, std::string_view local) noexcept {
    for (auto it = node.attributes.rbegin(); it != node.attributes.rend(); ++it)
        if (doc::iequals(it->first, local)) return it->second;
    return {};
}
}
