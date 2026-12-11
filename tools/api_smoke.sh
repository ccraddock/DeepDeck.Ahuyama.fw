#!/bin/sh
# Bad-input smoke test for the HTTP API. There is no host-side test harness, so
# this needs a real device:   tools/api_smoke.sh 192.168.4.1
#
# Every request is malformed and must be refused, and the device must still
# answer afterwards. Nothing here is accepted, so nothing is stored.

host=${1:?usage: $0 <device-ip>}
fail=0

expect400() { # description, method, path, body, [status wanted instead of 400]
	code=$(curl -s -o /dev/null -m 5 -w '%{http_code}' -X "$2" --data-binary "$4" "http://$host$3")
	alive=$(curl -s -o /dev/null -m 5 -w '%{http_code}' "http://$host/api/config")
	if [ "$code" = "${5:-400}" ] && [ "$alive" = 200 ]; then
		echo "ok    $1"
	else
		echo "FAIL  $1 (got $code, device then answered $alive)"
		fail=1
	fi
}

layer() { # uuid, left_encoder_map
	key='{"name":"a","key_code":4}'
	row="[$key,$key,$key,$key]"
	printf '{"uuid":"%s","name":"smoke","active":true,"row0":%s,"row1":%s,"row2":%s,"row3":%s,"left_encoder_map":%s,"right_encoder_map":%s,"gesture_map":%s}' \
		"$1" "$row" "$row" "$row" "$row" "$2" "$enc" \
		'{"up":0,"down":0,"left":0,"right":0,"near":0,"far":0}'
}
enc='{"cw":0,"ccw":0,"single_press":0,"long_press":0,"double_press":0}'
long=$(printf 'x%.0s' $(seq 200))

expect400 "layer update: empty object"       PUT  /api/layers '{}'
expect400 "layer create: empty object"       POST /api/layers '{}'
expect400 "layer update: no body"            PUT  /api/layers ''
expect400 "layer update: truncated JSON"     PUT  /api/layers '{"uuid":"abc","row0":[{"name":'
expect400 "layer update: unknown uuid"       PUT  /api/layers "$(layer zzzzzz "$enc")"
expect400 "layer create: uuid too long"      POST /api/layers "$(layer "$long" "$enc")"
expect400 "layer create: encoder field gone" POST /api/layers "$(layer smoke1 '{"cw":0}')"
expect400 "layer create: body too big"       POST /api/layers "$(layer smoke2 "$enc")$(printf ' %.0s' $(seq 5000))"
expect400 "macro update: empty object"       PUT  /api/macros '{}'
expect400 "macro update: keycode not a macro" PUT /api/macros '{"name":"m","keycode":0,"key":[4,0,0,0,0]}'
expect400 "wifi: 200 character ssid"         POST /api/connect "{\"ssid\":\"$long\",\"pass\":\"x\"}"
expect400 "led: not JSON"                    POST /api/led 'mode=1'
expect400 "active layer: empty object"       PUT  /api/layers/active '{}' 404
expect400 "active layer: unknown name"       PUT  /api/layers/active '{"name":"no such layer"}' 404
expect400 "active layer: not JSON"           PUT  /api/layers/active 'name=x'

if curl -s -m 5 "http://$host/api/layers/active" | grep -q '"pos"'; then
	echo "ok    active layer: GET reports a layer"
else
	echo "FAIL  active layer: GET reports a layer"
	fail=1
fi

exit $fail
