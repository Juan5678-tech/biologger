#pragma once

#include "config.h"

#include <cmath>
#include <cstdint>

// Alerte conservee dans l'etat persistant.
// Son acquittement reste gere par le code de transmission existant.
struct Alert {
    uint64_t id;
    float observed;
    float baseline;
    float coverage;
};

class Health {
public:
    struct Hour {
        int64_t key;
        double sum;
        uint16_t count;
    };

    // Conserver l'ordre et les types des champs :
    // persistence.cpp utilise cet etat.
    struct State {
        uint32_t version;

        int64_t firstUtc;
        int64_t currentHour;
        int64_t lastSlot;
        int64_t eligibleDay;

        Hour hours[25];

        double daySum;
        double referenceSum;

        uint16_t daySamples;
        uint16_t goodHours;
        uint16_t referenceDays;

        float baseline;

        bool episode;
        bool pending;

        Alert alert;
    };

    State s{};

    float mean = NAN;
    float coverage = 0.0f;
    bool usable = false;

    // Nouvelle version : protocole d'acquisition modifie.
    // v3 : periode des rafales reglable (600 s par defaut au lieu de 240 s) ;
    // une reference construite avec l'ancienne periode n'est pas reprise.
    static constexpr uint32_t VERSION = 3;

    void begin(int64_t utc)
    {
        s = State{};

        s.version = VERSION;
        s.firstUtc = utc;
        s.currentHour = utc / SECONDS_PER_HOUR;
        s.lastSlot = -1;

        // Attendre 48 h, puis commencer a la prochaine
        // frontiere de journee UTC.
        s.eligibleDay =
            (utc + ACCLIMATION_SECONDS + SECONDS_PER_DAY - 1)
            / SECONDS_PER_DAY;

        for (auto &hour : s.hours) {
            hour.key = -1;
        }

        resetResult();
    }

    bool valid() const
    {
        if (s.version != VERSION) {
            return false;
        }

        if (!validUtc(s.firstUtc)) {
            return false;
        }

        if (s.referenceDays > REFERENCE_DAYS) {
            return false;
        }

        if (!std::isfinite(s.baseline) || s.baseline < 0.0f) {
            return false;
        }

        if (!std::isfinite(s.referenceSum)
            || s.referenceSum < 0.0) {
            return false;
        }

        if (!std::isfinite(s.daySum) || s.daySum < 0.0) {
            return false;
        }

        if (s.goodHours > HOURS_PER_DAY
            || s.daySamples > BURSTS_PER_DAY) {
            return false;
        }

        for (const auto &hour : s.hours) {
            if (hour.count > BURSTS_PER_HOUR) {
                return false;
            }

            if (!std::isfinite(hour.sum) || hour.sum < 0.0) {
                return false;
            }
        }

        return true;
    }

    bool ready() const
    {
        return s.referenceDays == REFERENCE_DAYS
            && s.baseline > 0.0f;
    }

    void advance(int64_t utc)
    {
        if (!validUtc(utc)) {
            return;
        }

        if (s.version == 1 || s.version == 2) {
            // Ancien protocole : recommencer la reference.
            // Preserver une ancienne alerte encore en attente
            // si l'ancien etat nous a bien ete transmis.
            const bool hadPending = s.pending;
            const Alert previousAlert = s.alert;

            begin(utc);

            if (hadPending
                && previousAlert.id != 0
                && std::isfinite(previousAlert.observed)
                && std::isfinite(previousAlert.baseline)
                && std::isfinite(previousAlert.coverage)) {
                s.pending = true;
                s.alert = previousAlert;
            }
        } else if (!valid()) {
            begin(utc);
        }

        const int64_t targetHour = utc / SECONDS_PER_HOUR;
        const int64_t gap = targetHour - s.currentHour;

        // Correction d'horloge vers le passe ou longue interruption :
        // invalider les fenetres, sans fabriquer de donnees.
        if (gap < 0 || gap > MAX_ADVANCE_HOURS) {
            clearHours();

            s.currentHour = targetHour;
            s.lastSlot = -1;

            s.daySum = 0.0;
            s.daySamples = 0;
            s.goodHours = 0;

            const int64_t nextFullDay =
                (utc + SECONDS_PER_DAY - 1) / SECONDS_PER_DAY;

            if (s.eligibleDay < nextFullDay) {
                s.eligibleDay = nextFullDay;
            }

            resetResult();
            return;
        }

        // Fermer chaque heure terminee.
        while (s.currentHour < targetHour) {
            closeHour(s.currentHour);
            ++s.currentHour;
        }
    }

    bool add(int64_t utc, float value)
    {
        if (!validUtc(utc)
            || !std::isfinite(value)
            || value < 0.0f) {
            return false;
        }

        advance(utc);

        const int64_t slot = utc / cfg::BURST_PERIOD_S;

        // Une seule mesure acceptee par creneau.
        if (slot == s.lastSlot) {
            return false;
        }

        const int64_t hourKey = utc / SECONDS_PER_HOUR;
        auto &hour = s.hours[hourKey % HOUR_BUFFER_SIZE];

        if (hour.key != hourKey) {
            hour = Hour{};
            hour.key = hourKey;
        }

        if (hour.count >= BURSTS_PER_HOUR) {
            return false;
        }

        s.lastSlot = slot;

        hour.sum += value;
        ++hour.count;

        return true;
    }

    bool window(
        int64_t lastHour,
        float &value,
        float &cov
    ) const
    {
        value = NAN;
        cov = 0.0f;

        double sumOfHourlyMeans = 0.0;
        uint32_t sampleCount = 0;

        // Les 24 dernieres heures completes.
        for (int offset = 0; offset < HOURS_PER_DAY; ++offset) {
            const int64_t key = lastHour - offset;

            if (key < 0) {
                return false;
            }

            const auto &hour =
                s.hours[key % HOUR_BUFFER_SIZE];

            if (hour.key != key
                || hour.count < MIN_BURSTS_PER_HOUR) {
                return false;
            }

            sumOfHourlyMeans += hour.sum / hour.count;
            sampleCount += hour.count;
        }

        cov = static_cast<float>(sampleCount)
            / static_cast<float>(BURSTS_PER_DAY);

        if (sampleCount < MIN_BURSTS_PER_DAY) {
            return false;
        }

        // Meme poids pour chaque heure valide.
        value = static_cast<float>(
            sumOfHourlyMeans / HOURS_PER_DAY
        );

        return true;
    }

private:
    static constexpr int64_t SECONDS_PER_HOUR = 3600;
    static constexpr int64_t SECONDS_PER_DAY = 86400;

    static constexpr int HOURS_PER_DAY = 24;
    static constexpr int HOUR_BUFFER_SIZE = 25;

    static constexpr uint16_t REFERENCE_DAYS = 7;
    static constexpr int64_t ACCLIMATION_SECONDS =
        48 * SECONDS_PER_HOUR;

    static constexpr int64_t MAX_ADVANCE_HOURS = 720;

    // Borne superieure : 1er janvier 2100.
    static constexpr int64_t MAX_UTC = 4102444800LL;

    static_assert(
        cfg::BURST_PERIOD_S > 0,
        "La periode d'acquisition doit etre positive"
    );

    static_assert(
        cfg::BURST_PERIOD_S > 0
        && SECONDS_PER_HOUR % cfg::BURST_PERIOD_S == 0,
        "La periode doit diviser exactement une heure"
    );

    // Calcul automatique depuis la periode d'acquisition.
    static constexpr uint32_t BURSTS_PER_HOUR =
        SECONDS_PER_HOUR / cfg::BURST_PERIOD_S;

    static constexpr uint32_t BURSTS_PER_DAY =
        SECONDS_PER_DAY / cfg::BURST_PERIOD_S;

    // Au moins 75 % des acquisitions dans chaque heure.
    // Arrondi au superieur : 12 sur 15 a quatre minutes.
    static constexpr uint32_t MIN_BURSTS_PER_HOUR =
        (BURSTS_PER_HOUR * 3U + 3U) / 4U;

    // Au moins 80 % des acquisitions sur la journee.
    // 288 sur 360 a quatre minutes.
    static constexpr uint32_t MIN_BURSTS_PER_DAY =
        (BURSTS_PER_DAY * 4U + 4U) / 5U;

    static bool validUtc(int64_t utc)
    {
        return utc >= cfg::MIN_UTC && utc < MAX_UTC;
    }

    void resetResult()
    {
        mean = NAN;
        coverage = 0.0f;
        usable = false;
    }

    void clearHours()
    {
        for (auto &hour : s.hours) {
            hour = Hour{};
            hour.key = -1;
        }
    }

    void closeHour(int64_t hourKey)
    {
        const auto &hour =
            s.hours[hourKey % HOUR_BUFFER_SIZE];

        const uint16_t count =
            (hour.key == hourKey) ? hour.count : 0;

        const bool eligibleForReference =
            hourKey / HOURS_PER_DAY >= s.eligibleDay;

        // Construire la reference sur sept journees valides.
        if (s.referenceDays < REFERENCE_DAYS
            && eligibleForReference) {
            if (count >= MIN_BURSTS_PER_HOUR) {
                s.daySum += hour.sum / count;
                ++s.goodHours;
            }

            s.daySamples += count;
        }

        // Fin d'une journee UTC.
        if (hourKey % HOURS_PER_DAY == HOURS_PER_DAY - 1) {
            if (s.referenceDays < REFERENCE_DAYS
                && eligibleForReference
                && s.goodHours == HOURS_PER_DAY
                && s.daySamples >= MIN_BURSTS_PER_DAY) {
                s.referenceSum += s.daySum / HOURS_PER_DAY;

                ++s.referenceDays;

                s.baseline = static_cast<float>(
                    s.referenceSum / s.referenceDays
                );
            }

            s.daySum = 0.0;
            s.daySamples = 0;
            s.goodHours = 0;
        }

        resetResult();

        if (!ready()) {
            return;
        }

        usable = window(hourKey, mean, coverage);

        if (!usable) {
            return;
        }

        // Suspicion de baisse d'activite :
        // moyenne des 24 h <= 80 % de la reference.
        if (!s.episode && mean <= 0.8f * s.baseline) {
            s.episode = true;

            // Ne jamais ecraser une alerte non acquittee.
            if (!s.pending) {
                s.alert = Alert{
                    static_cast<uint64_t>(
                        (hourKey + 1) * SECONDS_PER_HOUR
                    ),
                    mean,
                    s.baseline,
                    coverage
                };

                s.pending = true;
            }
        }

        // Hysteresis pour autoriser un nouvel episode.
        // Ne constitue pas un acquittement de transmission.
        if (mean > 0.9f * s.baseline) {
            s.episode = false;
        }
    }
};