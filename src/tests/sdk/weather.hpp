#pragma once

// A module of the game's own (rule "@zigzag-engine/module").
class IWeather {
public:
    virtual ~IWeather() = default;
    [[nodiscard]] virtual int temperature() const = 0;
};

inline constexpr char kWeatherInterface[] = "Weather001";
