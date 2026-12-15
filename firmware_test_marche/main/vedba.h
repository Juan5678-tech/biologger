#pragma once
// VeDBA sur flux continu. Meme calcul que readBurst() du firmware terrain :
// composante statique = moyenne des STATIC_WINDOW derniers points (fenetre
// "arriere", point courant inclus), VeDBA = norme de (echantillon - statique).
// Les STATIC_WINDOW-1 premiers points apres un (re)demarrage ne donnent pas de valeur.
#include <cmath>

template <int W>
class VedbaFilter {
public:
    void reset() { n_ = 0; head_ = 0; sx_ = sy_ = sz_ = 0; }
    // Renvoie true et ecrit out si une valeur de VeDBA est disponible.
    bool push(float x, float y, float z, float &out) {
        if (n_ == W) {                       // retirer le plus ancien
            sx_ -= bx_[head_]; sy_ -= by_[head_]; sz_ -= bz_[head_];
        } else {
            ++n_;
        }
        bx_[head_] = x; by_[head_] = y; bz_[head_] = z;
        sx_ += x; sy_ += y; sz_ += z;
        head_ = (head_ + 1) % W;
        if (n_ < W) return false;
        const double dx = x - sx_ / W, dy = y - sy_ / W, dz = z - sz_ / W;
        out = float(std::sqrt(dx * dx + dy * dy + dz * dz));
        return true;
    }
private:
    float bx_[W]{}, by_[W]{}, bz_[W]{};
    double sx_ = 0, sy_ = 0, sz_ = 0;
    int n_ = 0, head_ = 0;
};
