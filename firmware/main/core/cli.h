// Serial CLI over USB-Serial/JTAG. Lines are queued and executed on the UI loop.
// Every command's output ends with a line "#END". Async device events print "#EVT ...".
#pragma once
typedef void (*cli_fn)(int argc, char** argv);
void cli_start();
void cli_poll();                       // call from the UI loop
void cli_register(const char* name, cli_fn fn, const char* help);
void cli_request_shot();
