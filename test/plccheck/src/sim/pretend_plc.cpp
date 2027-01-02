#include "pretend_plc.hpp"

#include <string>

constexpr int COUNT_MS = 1000;

static void add_motor_members(PretendPlc& plc, bool changed);
static void add_pump_members(PretendPlc& plc);
static void set_pumps(PretendPlc& plc);
static void set_pump(Vplc* vplc, const std::string& pump, int number);

bool pretend_make(PretendPlc& plc, const char* ip)
{
    Vplc* vplc = vplc_create();
    plc = PretendPlc();
    plc.vplc = vplc;
    plc.motor = vplc_add_type(vplc, "LT_Motor");
    add_motor_members(plc, false);
    plc.pump = vplc_add_type(vplc, "LT_Pump");
    add_pump_members(plc);
    int timer = vplc_add_type(vplc, "TIMER");
    int counter = vplc_add_type(vplc, "COUNTER");
    for (int type : { timer, counter })
    {
        vplc_add_member(vplc, type, "PRE", TAG_DINT, 1);
        vplc_add_member(vplc, type, "ACC", TAG_DINT, 1);
        vplc_add_member(vplc, type, type == timer ? "EN" : "CU", TAG_BOOL, 1);
        vplc_add_member(vplc, type, type == timer ? "TT" : "CD", TAG_BOOL, 1);
        vplc_add_member(vplc, type, "DN", TAG_BOOL, 1);
    }
    plc.conveyor = vplc_add_type(vplc, "Belt");
    vplc_add_member(vplc, plc.conveyor, "Length", TAG_DINT, 1);
    vplc_add_member(vplc, plc.conveyor, "Width", TAG_DINT, 1);
    vplc_add_member(vplc, plc.conveyor, "Jam", TAG_BOOL, 1);
    int waiting = vplc_add_type(vplc, "BeltWithTimer");
    vplc_add_member(vplc, waiting, "Delay", timer, 1);
    vplc_add_member(vplc, waiting, "Stops", TAG_DINT, 1);
    plc.valve = vplc_add_type(vplc, "ValveAddOn");
    vplc_add_member(vplc, plc.valve, "EnableIn", TAG_BOOL, 1);
    vplc_add_member(vplc, plc.valve, "EnableOut", TAG_BOOL, 1);
    vplc_add_member(vplc, plc.valve, "Opened", TAG_DINT, 1);
    int module = vplc_add_type(vplc, "AB:Made_Up_Safety:I:0");
    vplc_add_member(vplc, module, "Fault", TAG_DINT, 1);
    vplc_add_member(vplc, module, "Data", TAG_BOOL, 1);

    vplc_add_tag(vplc, "LT_Bool", TAG_BOOL, 1);
    vplc_add_tag(vplc, "LT_Sint", VPLC_SINT, 1);
    vplc_add_tag(vplc, "LT_Int", TAG_INT, 1);
    vplc_add_tag(vplc, "LT_Dint", TAG_DINT, 1);
    vplc_add_tag(vplc, "LT_Lint", VPLC_LINT, 1);
    vplc_add_tag(vplc, "LT_Real", TAG_REAL, 1);
    vplc_add_tag(vplc, "LT_String", VPLC_STRING, 1);
    vplc_add_tag(vplc, "LT_Bools", VPLC_DWORD, 2);
    vplc_add_tag(vplc, "LT_Timer", timer, 1);
    vplc_add_tag(vplc, "LT_Counter", counter, 1);
    int reals = vplc_add_tag(vplc, "LT_Reals", TAG_REAL, 12);
    vplc_set_dimensions(vplc, reals, 3, 4, 0);
    vplc_add_tag(vplc, "LT_Pump1", plc.pump, 1);
    vplc_add_tag(vplc, "LT_Pumps", plc.pump, 3);
    vplc_add_tag(vplc, "LT_Count", TAG_DINT, 1);
    vplc_add_tag(vplc, "LT_W_Bool", TAG_BOOL, 1);
    vplc_add_tag(vplc, "LT_W_Int", TAG_INT, 1);
    vplc_add_tag(vplc, "LT_W_Dint", TAG_DINT, 1);
    vplc_add_tag(vplc, "LT_W_Real", TAG_REAL, 1);
    vplc_add_tag(vplc, "Program:MainProgram.LT_Prog", TAG_DINT, 1);
    vplc_add_tag(vplc, "SpeedTest", TAG_DINT, 10000);
    vplc_add_tag(vplc, "Belt1", plc.conveyor, 1);
    vplc_add_tag(vplc, "Belt2", waiting, 1);
    vplc_add_tag(vplc, "Valve1", plc.valve, 1);
    vplc_add_tag(vplc, "Guard1", module, 1);

    vplc_set_integer(vplc, "LT_Bool", 1);
    vplc_set_integer(vplc, "LT_Sint", -5);
    vplc_set_integer(vplc, "LT_Int", -1234);
    vplc_set_integer(vplc, "LT_Dint", 123456);
    vplc_set_integer(vplc, "LT_Lint", 9000000000);
    vplc_set_real(vplc, "LT_Real", 12.5);
    vplc_set_text(vplc, "LT_String", "Hello");
    for (int bit : { 0, 5, 40 })
    {
        vplc_set_integer(vplc, ("LT_Bools[" + std::to_string(bit) + "]").c_str(), 1);
    }
    vplc_set_integer(vplc, "LT_Timer.PRE", 5000);
    vplc_set_integer(vplc, "LT_Timer.ACC", 1700);
    vplc_set_integer(vplc, "LT_Timer.TT", 1);
    vplc_set_integer(vplc, "LT_Counter.PRE", 100);
    for (int i = 0; i < 12; i++)
    {
        Value value = {};
        value.type = TAG_REAL;
        value.f = 1.25f + (float)i;
        vplc_set(vplc, reals, i, value);
    }
    set_pumps(plc);
    vplc_set_integer(vplc, "LT_W_Int", 7);
    vplc_set_integer(vplc, "LT_W_Dint", 70000);
    vplc_set_real(vplc, "LT_W_Real", 7.5);
    vplc_set_integer(vplc, "Program:MainProgram.LT_Prog", 777);
    vplc_set_integer(vplc, "Belt1.Length", 1200);
    vplc_set_integer(vplc, "Belt1.Width", 60);
    vplc_set_integer(vplc, "Belt2.Delay.PRE", 2000);
    vplc_set_integer(vplc, "Belt2.Stops", 12);
    vplc_set_integer(vplc, "Valve1.Opened", 31);
    vplc_set_integer(vplc, "Guard1.Fault", 4);
    return vplc_listen(vplc, ip) == 0;
}

static void add_motor_members(PretendPlc& plc, bool changed)
{
    vplc_add_member(plc.vplc, plc.motor, "Running", TAG_BOOL, 1);
    vplc_add_member(plc.vplc, plc.motor, "Faulted", TAG_BOOL, 1);
    vplc_add_member(plc.vplc, plc.motor, "Speed", TAG_REAL, 1);
    if (changed)
    {
        vplc_add_member(plc.vplc, plc.motor, "Hours", TAG_DINT, 1);
    }
    vplc_add_member(plc.vplc, plc.motor, "Starts", TAG_DINT, 1);
}

static void add_pump_members(PretendPlc& plc)
{
    vplc_add_member(plc.vplc, plc.pump, "Enabled", TAG_BOOL, 1);
    vplc_add_member(plc.vplc, plc.pump, "Mode", VPLC_SINT, 1);
    vplc_add_member(plc.vplc, plc.pump, "Level", TAG_INT, 1);
    vplc_add_member(plc.vplc, plc.pump, "Total", VPLC_LINT, 1);
    vplc_add_member(plc.vplc, plc.pump, "Name", VPLC_STRING, 1);
    vplc_add_member(plc.vplc, plc.pump, "Motor", plc.motor, 1);
    vplc_add_member(plc.vplc, plc.pump, "Temps", TAG_REAL, 4);
    vplc_add_member(plc.vplc, plc.pump, "Flags", VPLC_DWORD, 1);
}

static void set_pumps(PretendPlc& plc)
{
    set_pump(plc.vplc, "LT_Pump1", 1);
    for (int i = 0; i < 3; i++)
    {
        set_pump(plc.vplc, "LT_Pumps[" + std::to_string(i) + "]", 2 + i);
    }
}

static void set_pump(Vplc* vplc, const std::string& pump, int number)
{
    vplc_set_integer(vplc, (pump + ".Enabled").c_str(), number % 2);
    vplc_set_integer(vplc, (pump + ".Mode").c_str(), -number);
    vplc_set_integer(vplc, (pump + ".Level").c_str(), 100 + number);
    vplc_set_integer(vplc, (pump + ".Total").c_str(), 5000000000 + number);
    vplc_set_text(vplc, (pump + ".Name").c_str(), ("pump " + std::to_string(number)).c_str());
    vplc_set_integer(vplc, (pump + ".Motor.Faulted").c_str(), 1);
    vplc_set_real(vplc, (pump + ".Motor.Speed").c_str(), 10.5 + number);
    vplc_set_integer(vplc, (pump + ".Motor.Starts").c_str(), 200 + number);
    for (int i = 0; i < 4; i++)
    {
        vplc_set_real(vplc, (pump + ".Temps[" + std::to_string(i) + "]").c_str(),
                      20.0 + number + i * 0.25);
    }
    vplc_set_integer(vplc, (pump + ".Flags[" + std::to_string(3 * number) + "]").c_str(), 1);
}

void pretend_tick(PretendPlc& plc)
{
    vplc_tick(plc.vplc);
    int64_t now_ms = plc_monotonic_ms();
    if (now_ms >= plc.next_count_ms)
    {
        plc.next_count_ms = now_ms + COUNT_MS;
        vplc_set_integer(plc.vplc, "LT_Count", vplc_get_integer(plc.vplc, "LT_Count") + 1);
    }
}

void pretend_download_begin(PretendPlc& plc)
{
    vplc_download_begin(plc.vplc);
    vplc_clear_type(plc.vplc, plc.motor);
    add_motor_members(plc, true);
    vplc_add_tag(plc.vplc, "LT_Added", TAG_DINT, 1);
}

void pretend_download_end(PretendPlc& plc)
{
    vplc_download_end(plc.vplc);
    set_pumps(plc);
    vplc_set_integer(plc.vplc, "LT_Added", 99);
}

void pretend_destroy(PretendPlc& plc)
{
    if (plc.vplc != nullptr)
    {
        vplc_destroy(plc.vplc);
        plc.vplc = nullptr;
    }
}
