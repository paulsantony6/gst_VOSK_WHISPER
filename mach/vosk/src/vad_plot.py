import socket
import json
import threading
import matplotlib.pyplot as plt
from matplotlib.animation import FuncAnimation
from collections import deque

# Configuration
HOST = '0.0.0.0'   # Accept connections from any interface
PORT = 60001       # Default port
BUFFER_SIZE = 1024

# Plot data buffers
x_data = deque(maxlen=500)  # recent 500 points
y_data = deque(maxlen=500)

# Thread-safe lock for shared access
data_lock = threading.Lock()

def handle_client(conn):
    with conn:
        buffer = ""
        while True:
            try:
                data = conn.recv(BUFFER_SIZE).decode('utf-8')
                if not data:
                    break
                buffer += data
                while '\n' in buffer:
                    line, buffer = buffer.split('\n', 1)
                    try:
                        msg = json.loads(line)
                        with data_lock:
                            x_data.append(msg["time"])
                            y_data.append(msg["speech"])
                    except json.JSONDecodeError:
                        continue
            except ConnectionResetError:
                break

def start_server(host, port):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind((host, port))
        s.listen(1)
        print(f"Listening on {host}:{port}")
        conn, addr = s.accept()
        print(f"Connected by {addr}")
        handle_client(conn)

def update_plot(frame):
    with data_lock:
        plt.cla()
        plt.plot(list(x_data), list(y_data), color='blue')
        plt.ylim(-0.05, 1.05)
        plt.title("Real-time Speech Probability")
        plt.xlabel("Time (s)")
        plt.ylabel("Speech Probability")

if __name__ == "__main__":
    # Start server in a background thread
    server_thread = threading.Thread(target=start_server, args=(HOST, PORT), daemon=True)
    server_thread.start()

    # Launch plot
    plt.figure(figsize=(10, 4))
    ani = FuncAnimation(plt.gcf(), update_plot, interval=100)
    plt.tight_layout()
    plt.show()
