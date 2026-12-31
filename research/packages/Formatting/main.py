import json

def main():
    with open("testing_data.json", 'r') as f:
        data = json.load(fp=f)

    speed = data['speed']
    overhead = speed['timer_overhead']

    checkpoints = speed['format']['checkpoints']
    runs = speed['format']['total_runs']

    tests = speed['tests']
    methods = ["PInvoke", "WASM", "IPC"]

    performances = dict()
    for method in methods:
        performances[method] = dict()
        for size in tests.keys():
            latency_values = tests[size][method]
            latency_sum = 0
            for row in latency_values:
                for i in range(len(checkpoints)):
                    latency_sum += (row[i] - overhead)/checkpoints[i]
            latency_avg = latency_sum / (runs * len(checkpoints))  
            performances[method][size] = latency_avg
    print(json.dumps(performances, indent=4))

if __name__ == "__main__":
    main()