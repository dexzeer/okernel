import socket
for port in (8021, 8023, 8010, 8005):
    s = socket.socket()
    s.settimeout(0.5)
    try:
        s.connect(("127.0.0.1", port))
        print(port, "OPEN")
    except Exception as e:
        print(port, "closed", type(e).__name__)
    finally:
        s.close()
