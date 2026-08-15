import os
import sys

def split_file_by_lines(
    input_path,
    lines_per_chunk=10000000,
    prefix="large-file-part-"
):
    # Extract extension
    base, ext = os.path.splitext(input_path)

    with open(input_path, "r", newline="") as infile:
        part_num = 1
        line_count = 0
        outfile = None

        for line in infile:
            # If starting a new chunk, open a new file
            if line_count == 0:
                output_name = "{}{:04d}{}".format(prefix, part_num, ext)
                outfile = open(output_name, "w", newline="")
                print("Writing {}".format(output_name))

            outfile.write(line)
            line_count += 1

            # If chunk is full, close it and reset
            if line_count >= lines_per_chunk:
                outfile.close()
                part_num += 1
                line_count = 0

        # Close last file if still open
        if outfile and not outfile.closed:
            outfile.close()
            print("Final chunk written.")


if len(sys.argv) > 1:
    first_argument = sys.argv[1]
else:
    print("No arguments were provided.")
    
if __name__ == "__main__":
    split_file_by_lines(
        first_argument,
        lines_per_chunk=2000000,
        prefix = "{}-".format("-".join(first_argument.split("-", 2)[:2]))
    )
