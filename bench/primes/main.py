def main():
    count = 0
    for n in range(2, 5000000):
        prime, d = True, 2
        while d * d <= n:
            if n % d == 0:
                prime = False
                break
            d += 1
        count += prime
    print(count)
main()
