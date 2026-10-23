# Miyoo's audio server at MainUI's volume (vol 0-20 to dB, as runtime.sh).
v=$(jsonval vol)
exec audioserver $(echo $v | awk '{ printf "%.0f\n", 48 * (log(1 + $1) / log(10)) - 60 }')
