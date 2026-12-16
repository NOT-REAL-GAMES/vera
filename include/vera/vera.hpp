#pragma once
#include <vera/vera.h>
#include <stdexcept>
#include <memory>
#include <span>
namespace vera {
class Renderer {
    std::unique_ptr<Vera, decltype(&vera_destroy)> handle{nullptr, vera_destroy};

  public:
    explicit Renderer(const VeraConfig &config = vera_default_config())
        : handle(vera_create(&config), vera_destroy) {
        if (!handle)
            throw std::runtime_error(vera_error());
    }
    Vera *get() const noexcept { return handle.get(); }
    VeraBackend backend() const noexcept { return vera_backend(get()); }
    VeraFullRateGI fullRateGI() const noexcept { return vera_full_rate_gi(get()); }
    void setPointLights(std::span<const VeraPointLight> lights) {
        if (lights.size() > 65535)
            throw std::invalid_argument("Too many point lights");
        if (!vera_set_point_lights(get(), lights.data(), uint32_t(lights.size())))
            throw std::runtime_error(vera_error());
    }
    void setRestirDI(bool enabled) {
        if (!vera_set_restir_di(get(), enabled))
            throw std::runtime_error(vera_error());
    }
    VeraTicket render(const VeraFrame &frame) {
        VeraTicket t{};
        if (!vera_render(get(), &frame, &t))
            throw std::runtime_error(vera_error());
        return t;
    }
    VeraTicket render(const VeraFrame &frame, VkImageView motion) {
        VeraTicket t{};
        if (!vera_render_with_motion(get(), &frame, motion, &t))
            throw std::runtime_error(vera_error());
        return t;
    }
    VeraMetrics wait(uint64_t value) {
        VeraMetrics m{};
        if (!vera_wait(get(), value, &m))
            throw std::runtime_error(vera_error());
        return m;
    }
};
} // namespace vera
