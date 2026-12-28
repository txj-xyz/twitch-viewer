#include "images.hpp"

#include <cstring>

#include <stb/stb_image.h>
#include <algorithm>

#include <webp/decode.h>
#include <webp/demux.h>

#include "gl.hpp"
#include "http.hpp"

namespace {

struct Decoded {
    int w = 0, h = 0;
    std::vector<std::vector<unsigned char>> frames;  // RGBA, straight alpha
    std::vector<int> delays;
};

int sane_delay(int ms) { return ms <= 10 ? 100 : ms; }

bool decode_webp(const std::string& data, Decoded& out) {
    WebPAnimDecoderOptions opts;
    if (!WebPAnimDecoderOptionsInit(&opts)) return false;
    opts.color_mode = MODE_RGBA;
    opts.use_threads = 0;
    WebPData wd{reinterpret_cast<const uint8_t*>(data.data()), data.size()};
    WebPAnimDecoder* dec = WebPAnimDecoderNew(&wd, &opts);
    if (!dec) return false;
    WebPAnimInfo info;
    if (!WebPAnimDecoderGetInfo(dec, &info)) {
        WebPAnimDecoderDelete(dec);
        return false;
    }
    out.w = (int)info.canvas_width;
    out.h = (int)info.canvas_height;
    size_t bytes = (size_t)out.w * out.h * 4;
    int prev_ts = 0;
    while (WebPAnimDecoderHasMoreFrames(dec)) {
        uint8_t* buf;
        int ts;
        if (!WebPAnimDecoderGetNext(dec, &buf, &ts)) break;
        out.frames.emplace_back(buf, buf + bytes);
        out.delays.push_back(sane_delay(ts - prev_ts));
        prev_ts = ts;
    }
    WebPAnimDecoderDelete(dec);
    return !out.frames.empty();
}

// Optimized GIFs may leave out the LZW clear code that normally starts each frame (many channels' own
// cheermotes do). stb_image calls those corrupt, so put the code in. Returns the data unchanged if it
// isn't needed or the file doesn't parse.
std::string gif_with_clear_codes(const std::string& d) {
    auto at = [&](size_t i) -> size_t { return i < d.size() ? (unsigned char)d[i] : 0; };
    auto skip_blocks = [&](size_t i) {
        while (i < d.size() && at(i)) i += at(i) + 1;
        return i + 1;
    };
    auto palette = [](size_t flags) { return flags & 0x80 ? size_t(3) << ((flags & 7) + 1) : 0; };
    bool changed = false;
    size_t pos = 13 + palette(at(10));
    if (pos >= d.size()) return d;
    std::string out = d.substr(0, pos);
    while (pos < d.size() && at(pos) != 0x3B) {
        size_t start = pos;
        if (at(pos) == 0x21) {  // extension
            pos = skip_blocks(pos + 2);
            if (pos > d.size()) return d;
            out.append(d, start, pos - start);
            continue;
        }
        if (at(pos) != 0x2C) return d;
        pos += 10 + palette(at(pos + 9));  // image descriptor, local colors
        size_t min_bits = at(pos++);
        size_t blocks = pos;
        pos = skip_blocks(pos);
        if (pos > d.size() || min_bits < 1 || min_bits > 8) return d;
        size_t width = min_bits + 1, clear = size_t(1) << min_bits;
        std::string lzw;
        for (size_t i = blocks; at(i); i += at(i) + 1) lzw.append(d, i + 1, at(i));
        size_t first = 0;
        for (size_t i = 0; i < 2 && i < lzw.size(); i++) first |= size_t((unsigned char)lzw[i]) << (8 * i);
        if ((first & ((size_t(1) << width) - 1)) == clear) {
            out.append(d, start, pos - start);
            continue;
        }
        // Codes are packed from the lowest bit up: move them all along by one code.
        changed = true;
        out.append(d, start, blocks - start);
        std::string shifted;
        size_t acc = clear, bits = width;
        for (unsigned char c : lzw) {
            acc |= size_t(c) << bits;
            bits += 8;
            for (; bits >= 8; bits -= 8, acc >>= 8) shifted += char(acc & 0xFF);
        }
        if (bits) shifted += char(acc & 0xFF);
        for (size_t i = 0; i < shifted.size(); i += 255) {
            size_t n = std::min<size_t>(255, shifted.size() - i);
            out += char(n);
            out.append(shifted, i, n);
        }
        out += '\0';
    }
    out += char(0x3B);
    return changed ? out : d;
}

bool decode_stb(const std::string& raw, Decoded& out) {
    const std::string data = raw.compare(0, 4, "GIF8") == 0 ? gif_with_clear_codes(raw) : raw;
    auto* p = reinterpret_cast<const stbi_uc*>(data.data());
    int len = (int)data.size();
    bool is_gif = data.size() > 6 && memcmp(data.data(), "GIF8", 4) == 0;
    if (is_gif) {
        int* delays = nullptr;
        int w, h, z, comp;
        stbi_uc* px = stbi_load_gif_from_memory(p, len, &delays, &w, &h, &z, &comp, 4);
        if (!px) return false;
        out.w = w;
        out.h = h;
        size_t bytes = (size_t)w * h * 4;
        for (int i = 0; i < z; i++) {
            out.frames.emplace_back(px + i * bytes, px + (i + 1) * bytes);
            out.delays.push_back(sane_delay(delays ? delays[i] : 100));
        }
        stbi_image_free(px);
        if (delays) stbi_image_free(delays);  // allocated with STBI_MALLOC
        return !out.frames.empty();
    }
    int w, h, comp;
    stbi_uc* px = stbi_load_from_memory(p, len, &w, &h, &comp, 4);
    if (!px) return false;
    out.w = w;
    out.h = h;
    out.frames.emplace_back(px, px + (size_t)w * h * 4);
    out.delays.push_back(100);
    stbi_image_free(px);
    return true;
}

bool decode(const std::string& data, Decoded& out) {
    if (data.size() > 12 && memcmp(data.data(), "RIFF", 4) == 0 && memcmp(data.data() + 8, "WEBP", 4) == 0)
        return decode_webp(data, out);
    return decode_stb(data, out);
}

unsigned upload(const unsigned char* rgba, int w, int h) {
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return tex;
}

}  // namespace

ImTextureID Image::frame(double t) const {
    if (textures.empty()) return ImTextureID_Invalid;
    if (textures.size() == 1 || total_ms <= 0) return (ImTextureID)textures[0];
    int ms = (int)((long long)(t * 1000.0) % total_ms);
    for (size_t i = 0; i < delays_ms.size(); i++) {
        if (ms < delays_ms[i]) return (ImTextureID)textures[i];
        ms -= delays_ms[i];
    }
    return (ImTextureID)textures.back();
}

ImageCache::~ImageCache() {
    for (auto& [url, img] : map_)
        if (!img->textures.empty()) glDeleteTextures((GLsizei)img->textures.size(), img->textures.data());
}

std::shared_ptr<Image> ImageCache::get(const std::string& url) {
    if (auto it = map_.find(url); it != map_.end()) return it->second;
    auto img = std::make_shared<Image>();
    img->url = url;
    map_[url] = img;
    if (url.empty()) {
        img->state = Image::State::Failed;
        return img;
    }

    std::weak_ptr<Image> weak = img;
    pool_.submit([this, url, weak] {
        auto res = http_get(url);
        auto dec = std::make_shared<Decoded>();
        bool ok = res.ok() && decode(res.body, *dec);
        mq_.post([this, weak, dec, ok] {
            auto img = weak.lock();
            if (!img) return;
            generation_++;
            if (!ok) {
                img->state = Image::State::Failed;
                return;
            }
            img->width = dec->w;
            img->height = dec->h;
            img->delays_ms = dec->delays;
            img->total_ms = 0;
            for (int d : dec->delays) img->total_ms += d;
            for (auto& f : dec->frames) img->textures.push_back(upload(f.data(), dec->w, dec->h));
            img->state = Image::State::Ready;
        });
    });
    return img;
}
