#!/bin/sh
# Command-line tests against the demo and simulated supplies on pseudo-terminals.
# No hardware and no X display needed. Build first: make && gcc -O2 -o tools/fake_psu tools/fake_psu.c -lm
cd "$(dirname "$0")/.."
fail=0
pass=0
check() {  # check "description" expected-exit-code expected-output-fragment command...
    desc=$1 code=$2 want=$3; shift 3
    out=$("$@" 2>&1); rc=$?
    if [ "$rc" = "$code" ] && { [ -z "$want" ] || printf '%s' "$out" | grep -qF -- "$want"; }; then
        echo "ok   $desc"; pass=$((pass + 1))
    else
        echo "FAIL $desc (exit $rc)"; printf '%s\n' "$out" | sed 's/^/     /'; fail=1
    fi
}

check "version" 0 "2.0.0" ./psu-control --version
check "model list" 2 "e3631a e3632a e3640a e3644a" ./psu-control
check "model by argument" 0 "E3644A  demo" ./psu-control e3644a --status
for m in e3631a e3632a e3640a e3644a; do
    check "$m demo status" 0 "Measured" ./$m --demo --status
    check "$m help" 0 "--set CONTROL VALUE" ./$m --help
done
check "E3632A ACK only" 0 "ACK voltage 12 V (demo)" ./e3632a --set voltage 12
check "E3632A ocp" 0 "ACK ocp 3 A (demo)" ./e3632a --set ocp 3
check "E3640A has no ocp" 1 "NAK Expected" ./e3640a --set ocp 3
check "E3640A voltage bound" 1 "Allowed voltage: 0 to 20" ./e3640a --set voltage 21
check "E3644A current bound" 1 "Allowed current: 0 to 8" ./e3644a --set current 9
check "E3644A range" 0 "ACK range P20V (demo)" ./e3644a --set range p20v
check "E3631A needs rail" 1 "requires --rail" ./e3631a --set voltage 3
check "E3631A negative rail" 0 "ACK voltage -12 V on N25V (demo)" ./e3631a --rail N25V --set voltage -12
check "E3631A rail bound" 1 "Allowed voltage: -25 to 0" ./e3631a --rail N25V --set voltage 3
check "E3631A track global" 1 "without --rail" ./e3631a --rail P6V --set track on
check "E3631A bad rail" 2 "invalid choice" ./e3631a --rail P9V --status
check "rail only with status/set" 2 "Use --rail" ./e3631a --rail P6V
check "port and demo exclusive" 2 "not allowed" ./e3632a --demo --port /dev/null
check "delay bound" 2 "between 0 and 2" ./e3632a --command-delay 3 --status
check "missing port" 1 "No such file" ./e3632a --port /dev/ttyUSB99 --status

export PSU_CONTROL_NO_MODEM_LINES=1
F="--startup-delay 0 --command-delay 0"
pids=""
for M in E3631A E3632A E3640A E3644A; do
    ./tools/fake_psu --model $M --log /tmp/psu-test-$M.log > /tmp/psu-test-$M.port &
    pids="$pids $!"
done
sleep 1
P31=$(cat /tmp/psu-test-E3631A.port) P32=$(cat /tmp/psu-test-E3632A.port)
P40=$(cat /tmp/psu-test-E3640A.port) P44=$(cat /tmp/psu-test-E3644A.port)

check "live E3632A range" 0 "ACK range P30V" ./e3632a --port "$P32" $F --set range P30V
check "live E3632A voltage" 0 "ACK voltage 24 V" ./e3632a --port "$P32" $F --set voltage 24
check "live E3632A output" 0 "ACK output on" ./e3632a --port "$P32" $F --set output on
check "live E3632A rejects current above range" 1 "NAK Supply rejected CURR" ./e3632a --port "$P32" $F --set current 6
check "live E3632A status" 0 "Set       24.000 V" ./e3632a --port "$P32" $F --status
check "live E3640A range and voltage" 0 "ACK voltage 12 V" sh -c "./e3640a --port $P40 $F --set range P20V && ./e3640a --port $P40 $F --set voltage 12"
check "live E3640A status" 0 "Range     P20V" ./e3640a --port "$P40" $F --status
check "live E3644A current" 0 "ACK current 8 A" ./e3644a --port "$P44" $F --set current 8
check "live wrong model refused" 1 "Expected E3632A, received" ./e3632a --port "$P44" $F --status
check "live E3631A rail voltage" 0 "ACK voltage 12 V on P25V" ./e3631a --port "$P31" $F --rail P25V --set voltage 12
check "live E3631A tracking" 0 "ACK track on" ./e3631a --port "$P31" $F --set track on
check "live E3631A tracked rail" 0 "Set       -12.000 V" ./e3631a --port "$P31" $F --rail N25V --status
check "live E3631A output" 0 "ACK output on" ./e3631a --port "$P31" $F --set output on
check "live E3631A rejects 7 V on +6 V" 1 "Allowed voltage: 0 to 6" ./e3631a --port "$P31" $F --rail P6V --set voltage 7
sleep 0.5
check "returns to local" 0 "SYST:LOC" tail -1 /tmp/psu-test-E3632A.log
for M in E3631A E3632A E3640A E3644A; do
    check "$M no -410 errors" 1 "" grep -q -- "-410" /tmp/psu-test-$M.log
    check "$M one value per query" 1 "" grep -qE "APPL|;" /tmp/psu-test-$M.log
done

# A program stopped while a query reply was pending leaves -410 behind.
printf 'MEAS:VOLT?\n' > "$P32"
check "stale -410 is cleared at start" 0 "ACK output on" ./e3632a --port "$P32" $F --set output on
check "stale -410 is not reported" 1 "" sh -c "./e3632a --port $P32 $F --set output on 2>&1 | grep -q 410"
# A late reply that arrives before the identity query is skipped.
printf 'MEAS:VOLT? P6V\n' > "$P31"; sleep 0.4
check "late stray reply is skipped" 0 "ACK output off" ./e3631a --port "$P31" --set output off
check "default startup pacing" 0 "ACK output off" ./e3640a --port "$P40" --set output off
kill $pids
echo "$pass passed"
exit $fail
