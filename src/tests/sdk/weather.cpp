#include "weather.hpp"

#include "engine/interface/create_interface.hpp"

namespace {

class CWeather final : public IWeather {
public:
    [[nodiscard]] int temperature() const override { return 21; }
};

}  // namespace

ZIGZAG_EXPOSE_INTERFACE(CWeather, IWeather, kWeatherInterface)
ZIGZAG_EXPORT_MODULE()
