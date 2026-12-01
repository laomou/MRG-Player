#include "input/BrickInput.hpp"

#include <cassert>
#include <iostream>

using launcher::config::InputAction;
using launcher::input::BrickInputAdapter;
using launcher::input::BrickUiCommand;

int main() {
  using namespace launcher::input;

  assert(brickButtonAction(kBrickButtonA) == InputAction::A);
  assert(brickButtonAction(kBrickButtonB) == InputAction::B);
  assert(brickButtonAction(kBrickButtonX) == InputAction::X);
  assert(brickButtonAction(kBrickButtonY) == InputAction::Y);
  assert(brickButtonAction(kBrickButtonL1) == InputAction::L);
  assert(brickButtonAction(kBrickButtonR1) == InputAction::R);
  assert(!brickButtonAction(kBrickButtonMenu));
  assert(brickAxis(0) == SDL_CONTROLLER_AXIS_LEFTX);
  assert(brickAxis(1) == SDL_CONTROLLER_AXIS_LEFTY);
  assert(brickAxis(2) == SDL_CONTROLLER_AXIS_TRIGGERLEFT);
  assert(brickAxis(3) == SDL_CONTROLLER_AXIS_RIGHTX);
  assert(brickAxis(4) == SDL_CONTROLLER_AXIS_RIGHTY);
  assert(brickAxis(5) == SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
  assert(!brickAxis(6));

  BrickInputAdapter adapter;
  SDL_Event source{};
  source.type = SDL_JOYBUTTONDOWN;
  source.jbutton.which = 42;
  source.jbutton.state = SDL_PRESSED;
  source.jbutton.button = kBrickButtonA;
  auto translated = adapter.translateForUi(source);
  assert(translated.consumed && translated.hasEvent);
  assert(translated.event.type == SDL_CONTROLLERBUTTONDOWN);
  assert(translated.event.cbutton.which == 42);
  assert(translated.event.cbutton.button == SDL_CONTROLLER_BUTTON_A);

  source.jbutton.button = kBrickButtonB;
  translated = adapter.translateForUi(source);
  assert(translated.event.cbutton.button == SDL_CONTROLLER_BUTTON_B);
  source.jbutton.button = kBrickButtonX;
  translated = adapter.translateForUi(source);
  assert(translated.event.cbutton.button == SDL_CONTROLLER_BUTTON_X);
  source.jbutton.button = kBrickButtonY;
  translated = adapter.translateForUi(source);
  assert(translated.event.cbutton.button == SDL_CONTROLLER_BUTTON_Y);

  source.jbutton.button = kBrickButtonMenu;
  translated = adapter.translateForUi(source);
  assert(translated.event.cbutton.button == SDL_CONTROLLER_BUTTON_B);
  assert(brickMenuPressed(source));

  source.jbutton.button = kBrickButtonVolumeUp;
  translated = adapter.translateForUi(source);
  assert(translated.consumed && !translated.hasEvent);
  assert(translated.command == BrickUiCommand::VolumeUp);

  source = {};
  source.type = SDL_JOYAXISMOTION;
  source.jaxis.which = 42;
  source.jaxis.axis = 0;
  source.jaxis.value = 25000;
  translated = adapter.translateForUi(source);
  assert(translated.hasEvent);
  assert(translated.event.type == SDL_CONTROLLERAXISMOTION);
  assert(translated.event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX);
  assert(translated.event.caxis.value > 22000);
  // Held sticks remain axis events, rather than becoming repeatable d-pad
  // buttons. Menu screens can therefore repeat sticks without repeating hats.
  translated = adapter.translateForUi(source);
  assert(translated.hasEvent);
  assert(translated.event.type == SDL_CONTROLLERAXISMOTION);
  source.jaxis.value = 0;
  translated = adapter.translateForUi(source);
  assert(translated.hasEvent);
  assert(translated.event.type == SDL_CONTROLLERAXISMOTION);
  assert(translated.event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX);
  assert(translated.event.caxis.value == 0);
  source.jaxis.value = -25000;
  translated = adapter.translateForUi(source);
  assert(translated.hasEvent);
  assert(translated.event.caxis.value < -22000);

  adapter.reset();
  source.jaxis.axis = 1;
  source.jaxis.value = 25000;
  translated = adapter.translateForUi(source);
  assert(translated.hasEvent);
  assert(translated.event.type == SDL_CONTROLLERAXISMOTION);
  assert(translated.event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY);
  assert(translated.event.caxis.value > 22000);
  source.jaxis.value = 0;
  translated = adapter.translateForUi(source);
  assert(translated.hasEvent);
  assert(translated.event.type == SDL_CONTROLLERAXISMOTION);
  assert(translated.event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY);
  assert(translated.event.caxis.value == 0);

  std::cout << "Brick raw button and UI translations passed\n";
  return 0;
}
