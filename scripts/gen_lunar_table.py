"""Generate the Vietnamese lunar calendar table of the Assistant Core boards.

    python3 scripts/gen_lunar_table.py [first year] [last year]

The rules of the official calendar, in UTC+7: a month starts on the local day
of the new moon, the winter solstice falls in month 11, and when 13 months lie
between two month 11s, the first of them without a principal solar term is the
leap month. Thanh Minh is the day the sun reaches 15 degrees. The new moons and the sun's longitude follow Jean Meeus,
Astronomical Algorithms (2nd ed., chapters 49 and 25). The device only reads
the table, so it needs no astronomy.
"""
import datetime as dt
import math
import pathlib
import sys

OUTPUT = (pathlib.Path(__file__).resolve().parents[1]
          / "main/boards/assistantcore-common/lunar_table.inc")
VIETNAM = 7 / 24
JDN_OF_ORDINAL_0 = 1721425  # Julian day number of date.fromordinal(0)
SYNODIC_MONTH = 29.530588861

# (coefficient in days, power of E, multiples of M, M', F)
NEW_MOON_TERMS = [
    (-0.40720, 0, 0, 1, 0), (0.17241, 1, 1, 0, 0), (0.01608, 0, 0, 2, 0), (0.01039, 0, 0, 0, 2),
    (0.00739, 1, -1, 1, 0), (-0.00514, 1, 1, 1, 0), (0.00208, 2, 2, 0, 0), (-0.00111, 0, 0, 1, -2),
    (-0.00057, 0, 0, 1, 2), (0.00056, 1, 1, 2, 0), (-0.00042, 0, 0, 3, 0), (0.00042, 1, 1, 0, 2),
    (0.00038, 1, 1, 0, -2), (-0.00024, 1, -1, 2, 0), (-0.00007, 0, 2, 1, 0), (0.00004, 0, 0, 2, -2),
    (0.00004, 0, 3, 0, 0), (0.00003, 0, 1, 1, -2), (0.00003, 0, 0, 2, 2), (-0.00003, 0, 1, 1, 2),
    (0.00003, 0, -1, 1, 2), (-0.00002, 0, -1, 1, -2), (-0.00002, 0, 1, 3, 0), (0.00002, 0, 0, 4, 0),
]
# (coefficient in millionths of a day, angle at k = 0, degrees per k)
PLANET_TERMS = [
    (325, 299.77, 0.107408), (165, 251.88, 0.016321), (164, 251.83, 26.651886),
    (126, 349.42, 36.412478), (110, 84.66, 18.206239), (62, 141.74, 53.303771),
    (60, 207.14, 2.453732), (56, 154.84, 7.306860), (47, 34.52, 27.261239),
    (42, 207.19, 0.121824), (40, 291.34, 1.844379), (37, 161.72, 24.198154),
    (35, 239.56, 25.513099), (23, 331.55, 3.592518),
]


def sin(degrees):
    return math.sin(math.radians(degrees))


def delta_t(jd):
    """Dynamical time minus universal time, in days: 69 s in 2024, then a slow guess."""
    return (69 + 0.5 * max(0.0, (jd - 2460311) / 365.25)) / 86400


def new_moon(k):
    """Universal time of new moon number k (0 is 2000-01-06), as a Julian date."""
    t = k / 1236.85
    e = 1 - 0.002516 * t - 0.0000074 * t * t
    m = 2.5534 + 29.10535670 * k - 0.0000014 * t**2
    mm = 201.5643 + 385.81693528 * k + 0.0107582 * t**2 + 0.00001238 * t**3
    f = 160.7108 + 390.67050284 * k - 0.0016118 * t**2 - 0.00000227 * t**3
    node = 124.7746 - 1.56375588 * k + 0.0020672 * t**2
    jde = 2451550.09766 + SYNODIC_MONTH * k + 0.00015437 * t**2 - 0.000000150 * t**3
    jde += sum(c * e**p * sin(a * m + b * mm + d * f) for c, p, a, b, d in NEW_MOON_TERMS)
    jde -= 0.00017 * sin(node)
    jde += sum(c * 1e-6 * sin(start + rate * k) for c, start, rate in PLANET_TERMS)
    return jde - delta_t(jde)


def sun_longitude(jd):
    """Apparent longitude of the sun in degrees, right to about 0.01."""
    t = (jd + delta_t(jd) - 2451545.0) / 36525
    m = 357.52911 + 35999.05029 * t - 0.0001537 * t * t
    center = ((1.914602 - 0.004817 * t - 0.000014 * t * t) * sin(m)
              + (0.019993 - 0.000101 * t) * sin(2 * m) + 0.000289 * sin(3 * m))
    longitude = 280.46646 + 36000.76983 * t + 0.0003032 * t * t + center
    return (longitude - 0.00569 - 0.00478 * sin(125.04 - 1934.136 * t)) % 360


class Calendar:
    def __init__(self, utc_offset=VIETNAM):
        self.utc_offset = utc_offset

    def local_day(self, jd):
        return dt.date.fromordinal(math.floor(jd + 0.5 + self.utc_offset) - JDN_OF_ORDINAL_0)

    def term(self, day):
        """The principal term the sun is in as day begins: 0 to 11, 9 from the winter solstice."""
        midnight = day.toordinal() + JDN_OF_ORDINAL_0 - 0.5 - self.utc_offset
        return int(sun_longitude(midnight) // 30)

    def thanh_minh(self, year):
        """The day in April on which the sun reaches 15 degrees."""
        midnight = dt.date(year, 4, 1).toordinal() + JDN_OF_ORDINAL_0 - 0.5 - self.utc_offset
        return next(day for day in range(1, 10) if sun_longitude(midnight + day) >= 15)

    def months(self, first_year, last_year):
        """(first day, number, is leap) of the months from month 11 before first_year on."""
        k = round((first_year - 1 - 2000) * 12.3685) + 8
        starts = []
        while not starts or starts[-1].year < last_year + 2:
            starts.append(self.local_day(new_moon(k)))
            k += 1
        # Month 11 is the one in which the sun enters term 9. A month can hold two
        # terms, so it may begin in term 7 or end in term 10.
        elevenths = [i for i, (start, after) in enumerate(zip(starts, starts[1:]))
                     if self.term(start) in (7, 8) and self.term(after) in (9, 10)]
        result = []
        for begin, end in zip(elevenths, elevenths[1:]):
            leap = None
            if end - begin == 13:
                leap = next(i for i in range(begin + 1, end)
                            if self.term(starts[i]) == self.term(starts[i + 1]))
            number = 10
            for i in range(begin, end):
                number += i != leap
                result.append((starts[i], (number - 1) % 12 + 1, i == leap))
        return result

    def years(self, first_year, last_year):
        """year -> (Tet, leap month or 0, days of each month in order)."""
        listed = self.months(first_year, last_year)
        tets = [i for i, (_, number, leap) in enumerate(listed) if number == 1 and not leap]
        table = {}
        for begin, end in zip(tets, tets[1:]):
            days = [(listed[i + 1][0] - listed[i][0]).days for i in range(begin, end)]
            leap = next((listed[i][1] for i in range(begin, end) if listed[i][2]), 0)
            table[listed[begin][0].year] = (listed[begin][0], leap, days)
        return {year: table[year] for year in range(first_year, last_year + 1)}


def main():
    first, last = (int(a) for a in (sys.argv[1:] or ("2024", "2099")))
    lines = [
        "// Generated by scripts/gen_lunar_table.py. Do not edit.",
        f"// Vietnamese lunar years {first} to {last}. Bits 0-12: the month in that place has 30",
        "// days, not 29. Bits 13-16: the month that is repeated as a leap month, or 0.",
        "// Bits 17-22: days from 1 January to Tet. Bits 23-24: Thanh Minh, days from 3 April.",
        f"constexpr int kFirstLunarYear = {first};",
        "constexpr uint32_t kLunarYears[] = {",
    ]
    for year, (tet, leap, days) in Calendar().years(first, last).items():
        assert set(days) <= {29, 30} and len(days) == (13 if leap else 12), year
        value = sum(1 << i for i, n in enumerate(days) if n == 30)
        value |= leap << 13 | (tet - dt.date(year, 1, 1)).days << 17
        thanh_minh = Calendar().thanh_minh(year) - 3
        assert 0 <= thanh_minh <= 3, year
        value |= thanh_minh << 23
        note = f", leap month {leap}" if leap else ""
        lines.append(f"    0x{value:07X},  // {year}: Tet {tet:%d/%m}{note}")
    lines.append("};")
    OUTPUT.write_text("\n".join(lines) + "\n")
    print(f"{OUTPUT}: {last - first + 1} years")


if __name__ == "__main__":
    main()
