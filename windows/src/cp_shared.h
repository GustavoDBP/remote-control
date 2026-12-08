#pragma once
// Coisas que o serviço e o módulo da tela de login (RemoteControlCP.dll) precisam combinar.
#include <windows.h>

namespace rc {

// {5A40DCDC-A980-46CA-89FF-CBA0295869E5}
static const GUID kCpClsid = {0x5a40dcdc, 0xa980, 0x46ca, {0x89, 0xff, 0xcb, 0xa0, 0x29, 0x58, 0x69, 0xe5}};
static const wchar_t kCpClsidText[] = L"{5A40DCDC-A980-46CA-89FF-CBA0295869E5}";
static const wchar_t kCpDllName[] = L"RemoteControlCP.dll";

// Canal entre o serviço e a tela de login. Só SYSTEM consegue abrir.
// Cada mensagem é um JSON em UTF-8 (pipe em modo mensagem).
//   serviço -> tela: {"type":"logon","id":1,"sid":"S-1-5-...","display":"Gustavo","user":"...","domain":"...","password":"..."}
//                    {"type":"cancel"}
//   tela -> serviço: {"type":"hello","scenario":"logon"|"unlock"}
//                    {"type":"submitted","id":1}
//                    {"type":"result","id":1,"status":-1073741715,"substatus":0}
static const wchar_t kCpPipeName[] = L"\\\\.\\pipe\\RemoteControlLogon";

}  // namespace rc
