#include "binfo_pe.h"
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")

namespace eve::binfo::detail {
namespace {
constexpr uint64_t maxCertificateBytes = 256 * 1024;
constexpr size_t maxEntries = 8;
constexpr DWORD encoding = X509_ASN_ENCODING | PKCS_7_ASN_ENCODING;
constexpr int64_t secondsFrom1601To1970 = 11644473600;

struct Signer {
    wchar_t name[256]{}, issuer[256]{};
    FILETIME from{}, until{};
    bool found{};
};

// Reads the primary signer's certificate out of a PKCS #7 blob. This only parses: the signature, the chain and the
// revocation state are not checked and nothing is fetched from the network. False when the blob is not signed data.
bool decode(const BYTE* data, DWORD size, Signer& out) {
    HCRYPTMSG message = CryptMsgOpenToDecode(encoding, 0, 0, 0, nullptr, nullptr);
    if (!message) return false;
    const auto closeMessage = wil::scope_exit([&] { CryptMsgClose(message); });
    if (!CryptMsgUpdate(message, data, size, TRUE)) return false;
    DWORD type = 0, length = sizeof(type);
    if (!CryptMsgGetParam(message, CMSG_TYPE_PARAM, 0, &type, &length) || type != CMSG_SIGNED) return false;

    length = 0;
    alignas(8) BYTE info[8 * 1024];
    if (!CryptMsgGetParam(message, CMSG_SIGNER_CERT_INFO_PARAM, 0, nullptr, &length) || length < sizeof(CERT_INFO) || length > sizeof(info)) return true;
    if (!CryptMsgGetParam(message, CMSG_SIGNER_CERT_INFO_PARAM, 0, info, &length)) return true;

    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_MSG, encoding, 0, 0, message);
    if (!store) return true;
    const auto closeStore = wil::scope_exit([&] { CertCloseStore(store, 0); });
    const CERT_CONTEXT* certificate = CertGetSubjectCertificateFromStore(store, encoding, reinterpret_cast<CERT_INFO*>(info));
    if (!certificate) return true;
    const auto freeCertificate = wil::scope_exit([&] { CertFreeCertificateContext(certificate); });

    CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, out.name, ARRAYSIZE(out.name));
    CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, CERT_NAME_ISSUER_FLAG, nullptr, out.issuer, ARRAYSIZE(out.issuer));
    out.from = certificate->pCertInfo->NotBefore;
    out.until = certificate->pCertInfo->NotAfter;
    out.found = true;
    return true;
}

// Kept free of objects with destructors so that a fault inside crypt32 on a hostile blob ends in "not decoded".
bool decodeGuarded(const BYTE* data, DWORD size, Signer* out) noexcept {
    __try {
        return decode(data, size, *out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::wstring dateText(const FILETIME& time) {
    const int64_t ticks = static_cast<int64_t>((uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime);
    return utc(ticks / 10000000 - secondsFrom1601To1970);
}
}

Block signatureBlock(Context& ctx) {
    const auto& w = ctx.words;
    const auto& pe = ctx.pe;
    Block block;
    block.title = w.t(L"Signature");
    auto add = [&](std::wstring_view label, std::wstring value) { block.fields.push_back({w.t(label), std::move(value)}); };

    // Unlike the other directories this one holds a file offset, and the table is a list of WIN_CERTIFICATE entries.
    const auto& dir = pe.dir(dirSecurity);
    if (!dir.address || !dir.size) {
        add(L"Status", w.t(L"Not signed"));
        return block;
    }
    const uint64_t available = dir.address < pe.fileSize ? pe.fileSize - dir.address : 0;
    const uint64_t length = std::min<uint64_t>({dir.size, maxCertificateBytes, available});
    if (length < dir.size) ctx.partial = true;
    const Blob table = ctx.reader.read(dir.address, static_cast<size_t>(length));

    Signer signer;
    bool decoded = false;
    for (uint64_t at = 0, n = 0; n < maxEntries && table.has(at, 8); ++n) {
        const uint64_t entryLength = table.u32(at);
        if (entryLength < 8 || !table.has(at, entryLength)) break;
        if (table.u16(at + 6) == 2) {   // WIN_CERT_TYPE_PKCS_SIGNED_DATA
            decoded = decodeGuarded(reinterpret_cast<const BYTE*>(table.bytes().data()) + at + 8, static_cast<DWORD>(entryLength - 8), &signer);
            break;
        }
        at += (entryLength + 7) & ~uint64_t{7};
    }

    if (!decoded) {
        add(L"Status", w.fill(L"Certificate table present ({}), not decoded", {w.size(dir.size)}));
        return block;
    }
    add(L"Status", w.t(L"Signed (signature not verified)"));
    if (!signer.found) return block;
    if (const auto name = clean(signer.name, 256); !name.empty()) add(L"Signer", name);
    if (const auto issuer = clean(signer.issuer, 256); !issuer.empty()) add(L"Issuer", issuer);
    add(L"Certificate valid from", dateText(signer.from));
    add(L"Certificate valid until", dateText(signer.until));
    return block;
}
}
