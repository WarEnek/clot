#pragma once
#include "render.h"
#include "audio.h"

class Movie {
    struct Impl;
    std::unique_ptr<Impl> p;

  public:
    Movie(const Settings &settings, int width, int height);
    ~Movie();
    void frame(int index, Scene &scene, Render &render);
    void sound(Audio &audio, int64_t through);
    std::filesystem::path finish(int frames);
    bool hardware() const;
};
bool hasEncoder(bool hevc, bool hardwareOnly);
