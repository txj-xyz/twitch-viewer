#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "imgui.h"
#include "tasks.hpp"

// A (possibly animated) image living in GL textures. Owned by ImageCache, mutated only on the UI thread.
struct Image {
    enum class State { Loading, Ready, Failed };
    std::string url;
    State state = State::Loading;
    int width = 0, height = 0;
    std::vector<unsigned> textures;  // one per frame
    std::vector<int> delays_ms;
    int total_ms = 0;

    bool ready() const { return state == State::Ready && !textures.empty(); }
    bool animated() const { return textures.size() > 1; }
    ImTextureID frame(double t_seconds) const;
};

class ImageCache {
public:
    ImageCache(ThreadPool& pool, MainQueue& mq) : pool_(pool), mq_(mq) {}
    ~ImageCache();

    // Returns the cached image; starts downloading it on first request.
    std::shared_ptr<Image> get(const std::string& url);

    // Bumped whenever an image finishes loading (or fails), so layouts can refresh.
    int generation() const { return generation_; }

private:
    ThreadPool& pool_;
    MainQueue& mq_;
    std::unordered_map<std::string, std::shared_ptr<Image>> map_;
    int generation_ = 0;
};
