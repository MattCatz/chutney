# Nothing the UI waits for: read_uuid starts nine processes.
printf %s "$(read_uuid)" > /tmp/deviceSN
exit 0
