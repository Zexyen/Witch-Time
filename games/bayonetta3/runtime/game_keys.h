/* The [keyboard] text of controllers.ini, up to the mouse_camera line, for Bayonetta 3 (affogato/runtime/nnpad_sdl.c has the default
 * keys, which are this game's). */
#define GAME_KB_TEXT \
"; (Gameplay's pad buttons for each character are [general]'s bind_bayonetta and bind_viola: game = the Controls setting of the\r\n" \
";  game's Options, or for each Pro button in the order A B X Y STICK_L STICK_R L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN the button\r\n" \
";  you press for what it does in Type A, each one once. The game's Options, Controller, Controls sets them.)\r\n" \
"; Two keys for one button: separated by a comma (A = MOUSE2, ENTER). Pad and keyboard\r\n" \
"; work at the same time (no switch needed). The Pro buttons as Bayonetta 3 uses them (the game's Options, Controller page,\r\n" \
"; Type A; another Type there changes them on top of these):\r\n" \
"; punch\r\n" \
"X = MOUSE1\r\n" \
"; kick; confirm in menus\r\n" \
"A = MOUSE2, ENTER\r\n" \
"; jump; back in menus\r\n" \
"B = SPACE, BACKSPACE\r\n" \
"; shoot (hold)\r\n" \
"Y = E\r\n" \
"; dodge\r\n" \
"ZR = LSHIFT\r\n" \
"; Demon Slave (hold, with the attack keys)\r\n" \
"ZL = Q, MOUSE4\r\n" \
"; weapon switch\r\n" \
"L = R\r\n" \
"; stance change\r\n" \
"R = F\r\n" \
"; camera / lock-on\r\n" \
"STICK_R = MOUSE3, V\r\n" \
"; waypoint\r\n" \
"STICK_L = C\r\n" \
"; pause (also lets the mouse go)\r\n" \
"PLUS = ESC\r\n" \
"; subscreen\r\n" \
"MINUS = TAB\r\n" \
"; D-pad: left / up / right = Demon Select, down = taunt; moves in menus\r\n" \
"LEFT = LEFT, 1\r\nUP = UP, 2\r\nRIGHT = RIGHT, 3\r\nDOWN = DOWN, T\r\n" \
"; Left stick (moving; the menus too). A diagonal is as long as a straight push; WALK held = 0.4 of the travel (walking).\r\n" \
"LSTICK_LEFT = A\r\nLSTICK_UP = W\r\nLSTICK_RIGHT = D\r\nLSTICK_DOWN = S\r\nWALK = LCTRL\r\n" \
"; Right stick (the camera) from keys; the mouse moves it too\r\n" \
"RSTICK_LEFT = J\r\nRSTICK_UP = I\r\nRSTICK_RIGHT = L\r\nRSTICK_DOWN = K\r\n" \
"; The mouse moves the camera (the right stick) once you click into the game (borderless / fullscreen: at once): the cursor\r\n" \
"; is hidden and kept in the window (the capturing click is not passed to the game); Esc (pause) or Alt+Tab lets it go.\r\n" \
"; mouse_camera: on = the mouse turns the camera itself, as far as it moves; stick = the mouse is the right stick (the camera's\r\n" \
"; dead zone and top speed apply); off. Where the game has no free camera, on is the right stick too.\r\n" \
"; mouse_sensitivity: 1.0 = about 0.06 degrees a count (as the stick: full stick at 1200 counts a second); mouse_invert_y = on:\r\n" \
"; mouse up = camera down.\r\n"
