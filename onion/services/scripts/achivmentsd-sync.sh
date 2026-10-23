# Replays achivmentsd's queued awards. SIGUSR1 before achivmentsd installs
# its handler would kill it; s6 restarts it.
s6-svc -1 /run/service/achivmentsd
exit 0
