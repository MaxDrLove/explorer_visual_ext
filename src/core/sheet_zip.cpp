#include "sheet_zip.h"
#include <miniz.h>
#include <atomic>
#include <cstring>

namespace eve::sheet {
namespace {
constexpr size_t chunkSize = 64 * 1024, maxDirectory = 8 * MiB, maxMembers = 10'000;

unsigned le16(Bytes b, size_t i) { return octet(b, i) | octet(b, i + 1) << 8; }
uint32_t le32(Bytes b, size_t i) { return le16(b, i) | static_cast<uint32_t>(le16(b, i + 2)) << 16; }
uint64_t le64(Bytes b, size_t i) { return le32(b, i) | static_cast<uint64_t>(le32(b, i + 4)) << 32; }

std::string normalized(std::string_view name) {
    std::string out(name);
    std::ranges::replace(out, '\\', '/');
    while (out.starts_with("./")) out.erase(0, 2);
    while (out.starts_with('/')) out.erase(0, 1);
    return out;
}
std::string folded(std::string_view name) {
    std::string out = normalized(name);
    for (auto& c : out) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return out;
}

struct Directory {
    uint64_t offset{}, size{};
};
Result<Directory> locateDirectory(const IByteStream& stream) {
    const uint64_t length = stream.size();
    if (length < 22) return fail("Not a ZIP package");
    const auto tailSize = static_cast<size_t>(std::min<uint64_t>(length, 22 + 65535));
    auto tail = stream.read(length - tailSize, tailSize);
    if (!tail) return std::unexpected(tail.error());
    const Bytes t = *tail;
    if (t.size() < 22) return fail("Not a ZIP package");
    for (size_t i = t.size() - 22 + 1; i-- > 0;) {
        if (le32(t, i) != 0x06054b50 || i + 22 + le16(t, i + 20) > t.size()) continue;
        Directory dir{le32(t, i + 16), le32(t, i + 12)};
        const bool wide = le16(t, i + 10) == 0xffff || dir.size == 0xffffffff || dir.offset == 0xffffffff;
        const uint64_t endAt = length - tailSize + i;
        if (wide && endAt >= 20) {
            // ZIP64: a locator sits right before the end record and points to the 64-bit end record.
            auto locator = stream.read(endAt - 20, 20);
            if (locator && locator->size() == 20 && le32(*locator, 0) == 0x07064b50) {
                const uint64_t at = le64(*locator, 8);
                auto record = length >= 56 && at <= length - 56 ? stream.read(at, 56) : Result<Buffer>{};
                if (record && record->size() == 56 && le32(*record, 0) == 0x06064b50)
                    dir = {le64(*record, 48), le64(*record, 40)};
            }
        }
        return dir;
    }
    return fail("Not a ZIP package");
}

Result<std::vector<Member>> listMembers(const IByteStream& stream, const Directory& dir) {
    const uint64_t length = stream.size();
    if (!dir.size || dir.size > maxDirectory || dir.offset > length || dir.size > length - dir.offset)
        return fail("Invalid ZIP directory");
    auto raw = stream.read(dir.offset, static_cast<size_t>(dir.size));
    if (!raw) return std::unexpected(raw.error());
    const Bytes d = *raw;
    std::vector<Member> members;
    size_t at = 0;
    while (at + 46 <= d.size() && members.size() < maxMembers && le32(d, at) == 0x02014b50) {
        const size_t nameLength = le16(d, at + 28), extraLength = le16(d, at + 30), commentLength = le16(d, at + 32);
        const size_t next = at + 46 + nameLength + extraLength + commentLength;
        if (next > d.size()) break;
        Member member;
        member.encrypted = (le16(d, at + 8) & 1) != 0;
        member.method = static_cast<uint16_t>(le16(d, at + 10));
        member.packed = le32(d, at + 20);
        member.size = le32(d, at + 24);
        member.header = le32(d, at + 42);
        const bool wideSize = member.size == 0xffffffff, widePacked = member.packed == 0xffffffff,
                   wideHeader = member.header == 0xffffffff;
        for (size_t extra = at + 46 + nameLength, end = extra + extraLength; extra + 4 <= end;) {
            const size_t id = le16(d, extra), fieldLength = le16(d, extra + 2), fieldsEnd = extra + 4 + fieldLength;
            if (fieldsEnd > end) break;
            if (id == 1) {
                size_t p = extra + 4;
                const auto take = [&](bool wide, uint64_t& value) {
                    if (wide && p + 8 <= fieldsEnd) {
                        value = le64(d, p);
                        p += 8;
                    }
                };
                take(wideSize, member.size);
                take(widePacked, member.packed);
                take(wideHeader, member.header);
            }
            extra = fieldsEnd;
        }
        member.name = normalized(chars(d.subspan(at + 46, nameLength)));
        if (!member.name.empty() && !member.name.ends_with('/')) members.push_back(std::move(member));
        at = next;
    }
    return members;
}

// Inflates one part in 32 KiB steps and hands the bytes to xmllite (or to Zip::read) on request.
class PartStream final : public ISequentialStream {
    std::shared_ptr<IByteStream> source_;
    Budget* budget_;
    std::unique_ptr<tinfl_decompressor> inflator_;
    std::vector<uint8_t> window_;
    Buffer input_;
    size_t inputAt_{}, windowAt_{}, readyAt_{}, readyEnd_{};
    uint64_t offset_{}, remaining_{}, consumed_{}, produced_{}, limit_{};
    bool stored_{}, finished_{};
    std::atomic<LONG> references_{1};

    void load() {
        if (inputAt_ < input_.size() || !remaining_) return;
        const auto want = static_cast<size_t>(std::min<uint64_t>(remaining_, chunkSize));
        auto data = source_->read(offset_, want);
        input_.clear();
        inputAt_ = 0;
        if (!data || data->empty()) {
            remaining_ = 0;   // the file ends inside the part
            return;
        }
        input_ = std::move(*data);
        offset_ += input_.size();
        remaining_ -= std::min<uint64_t>(remaining_, input_.size());
    }
    void decode() {
        if (produced_ >= limit_ || budget_->spent()) {
            finished_ = true;
            return;
        }
        load();
        size_t delivered{};
        if (stored_) {
            delivered = std::min({input_.size() - inputAt_, window_.size(), static_cast<size_t>(limit_ - produced_)});
            if (!delivered) {
                finished_ = true;
                return;
            }
            std::memcpy(window_.data(), input_.data() + inputAt_, delivered);
            inputAt_ += delivered;
            consumed_ += delivered;
            readyAt_ = 0;
        } else {
            size_t inSize = input_.size() - inputAt_, outSize = window_.size() - windowAt_;
            const auto status = tinfl_decompress(inflator_.get(),
                reinterpret_cast<const mz_uint8*>(input_.data()) + inputAt_, &inSize, window_.data(),
                window_.data() + windowAt_, &outSize, remaining_ ? TINFL_FLAG_HAS_MORE_INPUT : 0);
            inputAt_ += inSize;
            consumed_ += inSize;
            readyAt_ = windowAt_;
            windowAt_ = (windowAt_ + outSize) & (window_.size() - 1);
            delivered = std::min<size_t>(outSize, static_cast<size_t>(limit_ - produced_));
            if (status == TINFL_STATUS_DONE || status < 0 || delivered < outSize) finished_ = true;
        }
        readyEnd_ = readyAt_ + delivered;
        produced_ += delivered;
        budget_->inflated += delivered;
        // A ratio this high is a bomb, not a worksheet (real ones compress 5-50 times).
        if (produced_ > 4 * MiB && produced_ / 1000 > consumed_) finished_ = true;
    }
public:
    PartStream(std::shared_ptr<IByteStream> source, uint64_t offset, const Member& member, size_t limit,
               Budget& budget)
        : source_(std::move(source)), budget_(&budget), window_(TINFL_LZ_DICT_SIZE), offset_(offset), limit_(limit),
          stored_(member.method == 0) {
        const uint64_t length = source_->size();
        remaining_ = offset < length ? std::min(member.packed, length - offset) : 0;
        if (!stored_) {
            inflator_ = std::make_unique<tinfl_decompressor>();
            tinfl_init(inflator_.get());
        }
    }
    size_t fetch(std::byte* out, size_t count) {
        size_t done = 0;
        while (done < count) {
            while (readyAt_ == readyEnd_ && !finished_) decode();
            if (readyAt_ == readyEnd_) break;
            const size_t n = std::min(count - done, readyEnd_ - readyAt_);
            std::memcpy(out + done, window_.data() + readyAt_, n);
            readyAt_ += n;
            done += n;
        }
        return done;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (id == __uuidof(IUnknown) || id == __uuidof(ISequentialStream)) {
            *out = static_cast<ISequentialStream*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++references_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto left = --references_;
        if (!left) delete this;
        return static_cast<ULONG>(left);
    }
    HRESULT STDMETHODCALLTYPE Read(void* data, ULONG size, ULONG* done) override {
        try {
            const size_t n = fetch(static_cast<std::byte*>(data), size);
            if (done) *done = static_cast<ULONG>(n);
            return n == size ? S_OK : S_FALSE;
        } catch (...) {
            if (done) *done = 0;
            return E_FAIL;   // nothing may escape into xmllite
        }
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
};
}

Result<Zip> Zip::open(std::shared_ptr<IByteStream> stream) try {
    if (!stream) return fail("Not a ZIP package");
    auto dir = locateDirectory(*stream);
    if (!dir) return std::unexpected(dir.error());
    auto members = listMembers(*stream, *dir);
    if (!members) return std::unexpected(members.error());
    Zip zip;
    zip.source_ = std::move(stream);
    zip.members_ = std::move(*members);
    for (size_t i = 0; i < zip.members_.size(); ++i) zip.index_.emplace(folded(zip.members_[i].name), i);
    return zip;
} catch (const std::bad_alloc&) {
    return fail("Out of memory", E_OUTOFMEMORY);
}

const Member* Zip::find(std::string_view name) const {
    const auto found = index_.find(folded(name));
    return found == index_.end() ? nullptr : &members_[found->second];
}

Result<wil::com_ptr<ISequentialStream>> Zip::stream(const Member& member, size_t limit, Budget& budget) const try {
    if (member.encrypted) return fail("Encrypted part", E_ACCESSDENIED);
    if (member.method != 0 && member.method != 8) return fail("Unsupported compression method");
    auto header = source_->read(member.header, 30);
    if (!header) return std::unexpected(header.error());
    if (header->size() != 30 || le32(*header, 0) != 0x04034b50) return fail("Invalid ZIP entry");
    const uint64_t start = member.header + 30 + le16(*header, 26) + le16(*header, 28);
    wil::com_ptr<ISequentialStream> part;
    part.attach(new PartStream(source_, start, member, limit, budget));
    return part;
} catch (const std::bad_alloc&) {
    return fail("Out of memory", E_OUTOFMEMORY);
}

Result<Buffer> Zip::read(const Member& member, size_t limit, Budget& budget) const try {
    auto part = stream(member, limit + 1, budget);
    if (!part) return std::unexpected(part.error());
    auto& reader = static_cast<PartStream&>(**part);
    Buffer out;
    out.reserve(static_cast<size_t>(std::min<uint64_t>(member.size, limit)));
    for (;;) {
        const size_t old = out.size();
        out.resize(old + chunkSize);
        const size_t n = reader.fetch(out.data() + old, chunkSize);
        out.resize(old + n);
        if (out.size() > limit) return fail("Part is too large", E_INVALIDARG);
        if (!n) return out;
    }
} catch (const std::bad_alloc&) {
    return fail("Out of memory", E_OUTOFMEMORY);
}

Result<wil::com_ptr<IXmlReader>> Zip::xml(const Member& member, size_t limit, Budget& budget) const {
    auto part = stream(member, limit, budget);
    if (!part) return std::unexpected(part.error());
    wil::com_ptr<IXmlReader> reader;
    HRESULT hr = CreateXmlReader(IID_PPV_ARGS(reader.put()), nullptr);
    if (SUCCEEDED(hr)) hr = reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit);
    if (SUCCEEDED(hr)) hr = reader->SetProperty(XmlReaderProperty_MaxElementDepth, 64);
    if (SUCCEEDED(hr)) hr = reader->SetInput(part->get());
    if (FAILED(hr)) return fail("Cannot read an XML part", hr);
    return reader;
}
}
