#pragma once
// Printing a photo. The dialog (which printer, paper, copies) is the one of the desktop, which GNOME, KDE, Xfce, Cinnamon...
// give through their portal (org.freedesktop.portal.Print). It says which paper was chosen, and it is handed a PDF of that
// size with the photo as big as it fits.
//
// All of it goes in a thread of its own: the window with the photo stays free.

#include "image_decode.h"

#include <SDL3/SDL.h>

#include <functional>
#include <memory>
#include <string>

namespace Print {

struct Job {
    SDL_Window* window = nullptr;
    std::string path;
    std::shared_ptr<const DecodedImage> pixels; // the whole photo, if it is at hand
    int frame = 0;                              // the one on screen, if it is animated
    int rotationSteps = 0;
    bool flipH = false;
    float width = 0.0f, height = 0.0f;          // as it is seen: turned
    std::function<void()> wake;                 // called from that thread when there is a message
};

bool Start(const Job& job);  // false if there is one already. From the main thread, like the rest
bool Busy();
std::string TakeMessage();   // what there is to say to the user, once
void Finish();               // the program closes: so does the dialog, but a photo that is on its way to the printer gets there

} // namespace Print
